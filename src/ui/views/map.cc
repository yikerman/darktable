/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/map.hpp"
#include "session/map_tiles.hpp"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presenter.hpp"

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
using surface = std::shared_ptr<cairo_surface_t>;

surface
_decode (const std::string &bytes)
{
  g_autoptr (GBytes) data = g_bytes_new_static (bytes.data (), bytes.size ());
  g_autoptr (GError) error = nullptr;
  g_autoptr (GdkTexture) texture = gdk_texture_new_from_bytes (data, &error);
  if (!texture)
    throw std::runtime_error (error->message);
  return texture_surface (texture);
}

void
_draw (cairo_t *cr, const surface &image, double x, double y, double side)
{
  const int w = cairo_image_surface_get_width (image.get ()),
            h = cairo_image_surface_get_height (image.get ());
  const double scale = side / std::max (w, h);
  cairo_save (cr);
  cairo_translate (cr, x + (side - w * scale) * .5,
                   y + (side - h * scale) * .5);
  cairo_scale (cr, scale, scale);
  cairo_set_source_surface (cr, image.get (), 0, 0);
  cairo_pattern_set_extend (cairo_get_source (cr), CAIRO_EXTEND_PAD);
  cairo_rectangle (cr, 0, 0, w, h);
  cairo_fill (cr);
  cairo_restore (cr);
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
  std::map<Key, surface> images;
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
            result = convert (pending.mapped ().get ());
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
  std::unique_ptr<thumb_table> strip;
  edit_events::subscription listener;
  geo::viewport view;
  geo::photographs photos;
  std::vector<geo::saved_region> areas;
  std::vector<geo::segment> track;
  std::vector<geo::marker> markers;
  std::optional<gesture_state> drag;
  std::optional<geo::region> draft;
  std::optional<point> pin;
  std::vector<facts_change> history;
  geo::edits preview;
  geo::tile_layer source;
  pictures<geo::tile_id, std::string> tiles;
  pictures<version_id, thumbnail_result> thumbs;
  std::optional<job<std::vector<geo::segment>>> loading;
  std::optional<job<std::vector<geo::place>>> search;
  gint64 next_search = 0;
  guint timer = 0;
  bool mapped = false, initial = true;
  GtkWidget *root, *canvas;
  GtkBox *track_list, *places;
  GtkLabel *status;
  GtkDropDown *mode, *style, *regions;
  GtkEntry *query, *zone, *capture, *region_name;
  GtkCheckButton *network, *overlays, *filtered, *all_areas, *outlines;
  GtkSpinButton *offset, *spacing, *minimum, *maximum, *nodes;

  state (catalog_store &store, edit_events &events, browse_session &browse,
         work_queue &workers, thumb_table::loader load)
      : store (store), events (events), browse (browse), workers (workers),
        loader (std::move (load))
  {
    root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    g_object_ref_sink (root);
  }

  ~state ()
  {
    listener.reset ();
    stop ();
    g_signal_handlers_disconnect_by_data (root, this);
    g_signal_handlers_disconnect_by_data (canvas, this);
    for (auto *toggle : { network, overlays, filtered, all_areas, outlines })
      g_signal_handlers_disconnect_by_data (toggle, this);
    for (auto *control : { spacing, minimum, maximum })
      g_signal_handlers_disconnect_by_data (control, this);
    unbind_input (canvas);
    unbind_transfer (canvas);
    unbind_transfer (strip->widget ());
    strip.reset ();
    g_object_unref (root);
  }

  void
  message (const std::string &text)
  {
    g_autofree char *safe = g_utf8_make_valid (text.c_str (), text.size ());
    gtk_label_set_text (status, safe);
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
    mapped = false;
    cancel_drag ();
    cancel_dialog (root);
    cancel_dialog (canvas);
    if (timer)
      g_source_remove (std::exchange (timer, 0));
    if (loading)
      loading->cancel ();
    loading.reset ();
    if (search)
      search->cancel ();
    search.reset ();
    tiles.clear ();
    thumbs.clear ();
    preview.clear ();
  }

  bool
  busy () const
  {
    return !tiles.requests.empty () || !thumbs.requests.empty () || loading
           || search;
  }

  void
  schedule ()
  {
    if (timer || !busy ())
      return;
    timer = g_timeout_add (
        24,
        [] (gpointer data) -> gboolean
          {
            auto self = static_cast<state *> (data)->shared_from_this ();
            try
              {
                self->poll ();
              }
            catch (const std::exception &error)
              {
                self->message (error.what ());
              }
            if (self->busy ())
              return G_SOURCE_CONTINUE;
            self->timer = 0;
            return G_SOURCE_REMOVE;
          },
        this);
  }

  void
  poll ()
  {
    if (loading && _ready (*loading))
      {
        auto work = std::exchange (loading, {});
        track = work->get ();
        show_track ();
      }
    if (search && _ready (*search))
      {
        auto work = std::exchange (search, {});
        show_results (work->get ());
      }
    auto fail = [this] (const char *error) { message (error); };
    tiles.collect (_decode, fail);
    thumbs.collect (
        [&] (const thumbnail_result &result)
          {
            if (!browse.current (result.ticket->cell))
              return surface{};
            g_autoptr (GdkTexture) image = frame_texture (result.frame);
            return texture_surface (image);
          },
        fail);
    request ();
    gtk_widget_queue_draw (canvas);
  }

  void
  layer (geo::tile_layer next)
  {
    tiles.clear ();
    source = std::move (next);
    request ();
    gtk_widget_queue_draw (canvas);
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
                          { return geo::load_tile (provider, id, stop); });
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
                         [row = std::move (row), load = loader,
                          size = 56 * gtk_widget_get_scale_factor (canvas)] (
                             std::stop_token stop)
                           { return load (row, size, stop); });
                   });
    schedule ();
  }

  void
  refresh ()
  {
    if (!mapped)
      return;
    cancel_drag ();
    preview.clear ();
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
    strip->refresh ();
    if (initial && view.width > 1)
      {
        initial = false;
        fit (false);
      }
    else
      update ();
  }

  void
  fit (bool selection)
  {
    std::vector<point> positions;
    for (const auto &[id, photo] : photos)
      if (photo.gps
          && (selection ? browse.selection ().contains (id)
                        : !files::read (filtered) || browse.position (id)))
        positions.push_back (*photo.gps);
    if (positions.empty () && selection && browse.anchor ())
      if (auto p = photos.at (*browse.anchor ()).gps)
        positions.push_back (*p);
    view.fit (positions);
    update ();
  }

  void
  update ()
  {
    if (!mapped)
      return;
    cancel_transfer (canvas);
    markers.clear ();
    if (display (files::read (style)) != display::none)
      markers = view.markers (
          photos, preview, files::read (filtered) ? &browse : nullptr,
          files::read (spacing), files::read (minimum), files::read (maximum));
    request ();
    gtk_widget_queue_draw (canvas);
  }

  void
  commit (geo::edits changes)
  {
    auto result = geo::apply (store, events, changes);
    message (std::to_string (result.versions.size ()) + " "
             + _ ("photographs updated"));
    if (!result.versions.empty ())
      history.push_back (std::move (result));
  }

  void
  change (const browse_targets &targets, auto edit)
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
        edit (after);
        modifications[id] = { before, std::move (after) };
      }
    commit (std::move (modifications));
  }

  void
  place (const browse_targets &targets, point where)
  {
    change (targets, [where] (geo::observation &photo) { photo.gps = where; });
  }

  void
  undo ()
  {
    if (history.empty ())
      return;
    if (!undo_facts (store, events, history.back ()))
      throw std::invalid_argument (_ ("the photographs changed"));
    history.pop_back ();
    message (_ ("geotag edit undone"));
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
    strip->refresh ();
    gtk_widget_queue_draw (canvas);
  }

  void
  gesture (drag_phase phase, pointer_sample cursor)
  {
    const screen_point p{ cursor.x, cursor.y };
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (canvas);
        drag.emplace (gesture_state{
            view, cursor, tool (files::read (mode)), browse.freeze (), {} });
        if (drag->action == tool::rectangle || drag->action == tool::ellipse)
          drag->previous = std::exchange (draft, {});
        if (drag->action == tool::navigate)
          for (auto it = markers.rbegin (); it != markers.rend (); ++it)
            if (std::hypot (it->position.x - p.x, it->position.y - p.y) < 15)
              {
                drag->hit = it->versions;
                if (!browse.selection ().contains (it->versions.front ()))
                  drag->targets.versions = drag->hit;
                break;
              }
        return;
      }
    if (!drag)
      return;
    const bool pan = drag->action == tool::navigate && drag->hit.empty ();
    if (phase == drag_phase::cancel
        || drag->targets.generation != browse.generation ()
        || (phase == drag_phase::end && !pan
            && (p.x < 0 || p.y < 0 || p.x >= view.width
                || p.y >= view.height)))
      {
        cancel_drag ();
        return;
      }
    const double dx = p.x - drag->cursor.x, dy = p.y - drag->cursor.y;
    const bool moved = std::hypot (dx, dy) >= 4;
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
    if (phase == drag_phase::end)
      {
        const auto gesture = std::exchange (drag, {});
        if (gesture->action == tool::navigate && !gesture->hit.empty ()
            && !moved)
          select (gesture->hit, cursor.modifiers);
        else if (gesture->action == tool::position || !gesture->hit.empty ())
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
    if (loading)
      loading->cancel ();
    loading = workers.submit ([path] (std::stop_token stop)
                                { return geo::read_gpx (path, stop); });
    if (!loading)
      throw std::runtime_error (_ ("cannot start GPX import"));
    message (_ ("reading GPX track"));
    schedule ();
  }

  void
  show_track ()
  {
    _clear (track_list);
    preview.clear ();
    std::vector<point> points;
    for (std::size_t i = 0; i < track.size (); ++i)
      {
        const auto &part = track[i];
        const auto label = std::to_string (i + 1) + "  " + part.name + "  ("
                           + std::to_string (part.samples.size ()) + ")";
        auto *toggle = files::toggle (track_list, label.c_str (), true);
        auto update = action (
            [i, toggle] (state &s)
              {
                s.track.at (i).enabled = files::read (toggle);
                s.preview.clear ();
                s.update ();
              });
        using callback = decltype (update);
        g_signal_connect_data (
            toggle, "toggled",
            G_CALLBACK (+[] (GtkCheckButton *, callback *fn) { (*fn) (); }),
            new callback (std::move (update)), [] (gpointer data, GClosure *)
              { delete static_cast<callback *> (data); }, G_CONNECT_DEFAULT);
        for (const auto &sample : part.samples)
          points.push_back (sample.gps);
      }
    view.fit (points);
    message (std::to_string (track.size ()) + " "
             + _ ("track segments loaded"));
    update ();
  }

  std::chrono::microseconds
  shift () const
  {
    return std::chrono::microseconds (
        std::llround (gtk_spin_button_get_value (offset) * 1e6));
  }

  void
  match ()
  {
    preview = geo::match (track, photos, browse.freeze ().versions,
                          files::read (zone), shift ());
    message (std::to_string (preview.size ()) + " "
             + _ ("photographs matched"));
    update ();
  }

  void
  show_results (const std::vector<geo::place> &found)
  {
    _clear (places);
    for (const auto &entry : found)
      {
        auto *control = files::button (
            places, entry.name.c_str (),
            action (
                [entry] (state &s)
                  {
                    s.pin = entry.center;
                    s.draft.reset ();
                    if (entry.outline.size () >= 3
                        && entry.outline.size ()
                               <= std::size_t (files::read (s.nodes)))
                      {
                        s.draft = geo::region{ entry.name, geo::shape::polygon,
                                               entry.outline };
                        s.view.fit (entry.outline);
                      }
                    else
                      s.view.fit (std::array{ entry.center });
                    gtk_editable_set_text (GTK_EDITABLE (s.region_name),
                                           entry.name.c_str ());
                    s.update ();
                  }));
        auto *label = GTK_LABEL (gtk_button_get_child (GTK_BUTTON (control)));
        gtk_label_set_max_width_chars (label, 30);
        gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_END);
        gtk_widget_set_tooltip_text (control, entry.name.c_str ());
      }
    message (found.empty () ? _ ("no matching places")
                            : _ ("search results from OpenStreetMap"));
  }

  void
  find ()
  {
    const auto name = files::read (query);
    if (name.empty ())
      return;
    if (search)
      search->cancel ();
    search.reset ();
    _clear (places);
    try
      {
        pin = geo::parse_point (name);
      }
    catch (const std::invalid_argument &)
      {
        if (!files::read (network))
          throw std::invalid_argument (
              _ ("enter latitude, longitude or enable online search"));
        const auto now = g_get_monotonic_time ();
        if (now < next_search)
          throw std::invalid_argument (
              _ ("wait a second before searching again"));
        next_search = now + G_TIME_SPAN_SECOND;
        search
            = workers.submit ([name] (std::stop_token stop)
                                { return geo::search_places (name, stop); });
        if (!search)
          throw std::runtime_error (_ ("cannot start place search"));
        schedule ();
        return;
      }
    view.center = *pin;
    update ();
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
    history.clear ();
    draft.reset ();
    auto it = std::ranges::find (areas, saved.id, &geo::saved_region::id);
    gtk_drop_down_set_selected (regions, it - areas.begin ());
    update ();
  }

  void
  map_controls (GtkBox *panel)
  {
    auto *box = files::section (panel, _ ("map"));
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
    auto *bar = _row (box);
    button (bar, _ ("fit all"), [] (state &s) { s.fit (false); });
    button (bar, _ ("fit selection"), [] (state &s) { s.fit (true); });
    button (bar, _ ("zoom in"), [] (state &s) { s.zoom (1); });
    button (bar, _ ("zoom out"), [] (state &s) { s.zoom (-1); });
    query = files::text (box, _ ("latitude, longitude"), {});
    gtk_entry_set_placeholder_text (query, _ ("or place name"));
    bar = _row (box);
    button (bar, _ ("find"), [] (state &s) { s.find (); });
    button (bar, _ ("set coordinates"),
            [] (state &s)
              {
                s.place (s.browse.freeze (),
                         geo::parse_point (files::read (s.query)));
              });
    button (bar, _ ("clear GPS"),
            [] (state &s)
              {
                s.change (s.browse.freeze (),
                          [] (geo::observation &o) { o.gps.reset (); });
              });
    button (bar, _ ("undo"), [] (state &s) { s.undo (); });
    places = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
    gtk_box_append (box, GTK_WIDGET (places));
    button (box, _ ("place selection at map center"),
            [] (state &s) { s.place (s.browse.freeze (), s.view.center); });

    box = files::section (panel, _ ("locations"));
    regions = files::choice (box, _ ("saved locations"), {}, 0);
    bar = _row (box);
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
    button (bar, _ ("filter"),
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
    button (bar, _ ("delete"),
            [] (state &s)
              {
                const auto area = s.selected_area ();
                ask (s.root, _ ("delete this location?"),
                     { { _ ("delete"), s.action (
                                           [area] (state &now)
                                             {
                                               geo::delete_region (now.store,
                                                                   now.events,
                                                                   area);
                                               now.history.clear ();
                                             }) } });
              });
    button (bar, _ ("clear drawing"),
            [] (state &s)
              {
                s.draft.reset ();
                s.pin.reset ();
                s.update ();
              });

    box = files::section (panel, _ ("geotagging"));
    zone = files::text (box, _ ("camera time zone"), "UTC");
    gtk_widget_set_tooltip_text (GTK_WIDGET (zone),
                                 _ ("time zone for dates without an offset, "
                                    "for example Europe/Berlin"));
    capture = files::text (box, _ ("capture time"), {});
    gtk_entry_set_placeholder_text (capture, "YYYY-MM-DDThh:mm:ss");
    offset = files::number (box, _ ("offset in seconds"), -863913600,
                            863913600, 0);
    gtk_spin_button_set_digits (offset, 3);
    gtk_spin_button_set_increments (offset, .001, 1.);
    bar = _row (box);
    button (bar, _ ("set time"),
            [] (state &s)
              {
                const auto value = files::read (s.capture);
                geo::parse_time (value, files::read (s.zone));
                s.change (s.browse.freeze (), [&] (geo::observation &o)
                            { o.capture_time = value; });
              });
    button (bar, _ ("apply offset"),
            [] (state &s)
              {
                s.change (s.browse.freeze (),
                          [&] (geo::observation &o)
                            {
                              o.capture_time = geo::shift_time (
                                  o.capture_time, files::read (s.zone),
                                  s.shift ());
                            });
              });
    bar = _row (box);
    button (bar, _ ("open GPX"),
            [] (state &s)
              {
                choose_files (s.root, file_choice::open, _ ("open GPX track"),
                              [weak = s.weak_from_this ()] (file_reply reply)
                                {
                                  if (auto owner = weak.lock ())
                                    owner->action (
                                        [&] (state &now)
                                          {
                                            if (!reply.error.empty ())
                                              now.message (reply.error);
                                            else if (!reply.paths.empty ())
                                              now.read_track (
                                                  reply.paths.front ());
                                          }) ();
                                });
              });
    button (bar, _ ("preview"), [] (state &s) { s.match (); });
    button (bar, _ ("apply preview"),
            [] (state &s)
              {
                if (s.preview.empty ())
                  throw std::invalid_argument (
                      _ ("preview matching photographs first"));
                s.commit (s.preview);
              });
    button (bar, _ ("clear"),
            [] (state &s)
              {
                if (s.loading)
                  s.loading->cancel ();
                s.loading.reset ();
                s.track.clear ();
                s.show_track ();
              });
    track_list = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
    gtk_box_append (box, GTK_WIDGET (track_list));
  }

  void
  settings (GtkBox *panel)
  {
    auto *box = files::section (panel, _ ("map settings"));
    auto *bar = _row (box);
    button (bar, _ ("offline grid"), [] (state &s) { s.layer ({}); });
    button (bar, _ ("local XYZ tiles"),
            [] (state &s)
              {
                choose_files (s.root, file_choice::folder,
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
    network = files::toggle (box, _ ("allow online maps and place searches"),
                             false);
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
    overlays = files::toggle (box, _ ("show map coordinates"), true);
    filtered = files::toggle (box, _ ("only show current collection"), true);
    all_areas = files::toggle (box, _ ("show all locations"), true);
    outlines = files::toggle (box, _ ("show search outline"), true);
    style = files::choice (box, _ ("photo markers"),
                           { _ ("count"), _ ("thumbnail"), _ ("none") }, 0);
    spacing = files::number (box, _ ("group size in pixels"), 1, 100, 25);
    minimum = files::number (box, _ ("minimum group"), 1, 10, 1);
    maximum = files::number (box, _ ("maximum markers"), 10, 100000, 100);
    nodes
        = files::number (box, _ ("maximum outline points"), 3, 100000, 10000);
    for (auto *toggle : { network, overlays, filtered, all_areas, outlines })
      g_signal_connect (
          toggle, "toggled",
          G_CALLBACK (+[] (GtkCheckButton *, state *s)
                        {
                          if (!files::read (s->network))
                            {
                              if (s->search)
                                s->search->cancel ();
                              s->search.reset ();
                              if (std::holds_alternative<geo::openstreetmap> (
                                      s->source))
                                s->layer ({});
                            }
                          s->update ();
                        }),
          this);
    for (auto *control : { spacing, minimum, maximum })
      g_signal_connect (
          control, "value-changed",
          G_CALLBACK (+[] (GtkSpinButton *, state *s) { s->update (); }),
          this);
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
      undo ();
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
      fit (false);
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
        preview.clear ();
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
        canvas,
        { .drag = [this] (drag_phase phase, pointer_sample point)
            { action ([=] (state &s) { s.gesture (phase, point); }) (); },
          .secondary =
              [this] (pointer_sample p)
            {
              auto targets = browse.freeze ();
              auto gps = view.unproject ({ p.x, p.y });
              const GdkRectangle at{ int (p.x), int (p.y), 1, 1 };
              popup_menu (canvas,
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
        strip->widget (), {},
        [this] () -> std::optional<transfer_payload>
          {
            auto targets = browse.freeze ();
            if (targets.versions.empty ())
              return {};
            return version_transfer{ session_id{ targets.generation },
                                     std::move (targets.versions) };
          });
    bind_transfer (
        canvas,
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
    auto *box = _row (GTK_BOX (root));
    canvas = drawing_area (
        _ ("photo map"), 180, 140,
        [weak] (const paint_context &ctx)
          {
            if (auto self = weak.lock ())
              self->draw (ctx);
          },
        GTK_ACCESSIBLE_ROLE_GROUP);
    gtk_widget_set_hexpand (canvas, true);
    gtk_widget_set_vexpand (canvas, true);
    gtk_widget_set_focusable (canvas, true);
    gtk_box_append (box, canvas);
    auto *side = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
    gtk_scrolled_window_set_min_content_width (side, 334);
    gtk_scrolled_window_set_policy (side, GTK_POLICY_AUTOMATIC,
                                    GTK_POLICY_AUTOMATIC);
    gtk_box_append (box, GTK_WIDGET (side));
    auto *panel = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 14));
    gtk_scrolled_window_set_child (side, GTK_WIDGET (panel));
    status = GTK_LABEL (gtk_label_new (
        _ ("drag to pan, scroll to zoom, drop photographs or a GPX file")));
    gtk_label_set_ellipsize (status, PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign (status, 0);
    gtk_box_append (GTK_BOX (root), GTK_WIDGET (status));
    strip = std::make_unique<thumb_table> (
        browse, workers, loader,
        [weak] (version_id id)
          {
            if (auto s = weak.lock ())
              {
                const auto found = s->photos.find (id);
                if (found == s->photos.end ())
                  return;
                const auto &item = found->second;
                gtk_editable_set_text (GTK_EDITABLE (s->capture),
                                       item.capture_time.c_str ());
                if (item.gps)
                  {
                    s->view.center = *item.gps;
                    gtk_editable_set_text (GTK_EDITABLE (s->query),
                                           geo::encode (*item.gps).c_str ());
                  }
                s->update ();
              }
          });
    strip->filmstrip (7);
    gtk_box_append (GTK_BOX (root), strip->widget ());
    map_controls (panel);
    settings (panel);
    bind ();
    g_signal_connect (root, "map",
                      G_CALLBACK (+[] (GtkWidget *, state *s)
                                    {
                                      s->mapped = true;
                                      s->action ([] (state &s)
                                                   { s.refresh (); }) ();
                                    }),
                      this);
    g_signal_connect (root, "unmap",
                      G_CALLBACK (+[] (GtkWidget *, state *s) { s->stop (); }),
                      this);
    g_signal_connect (
        canvas, "resize",
        G_CALLBACK (+[] (GtkDrawingArea *, int w, int h, state *s)
                      {
                        s->cancel_drag ();
                        s->view.width = w;
                        s->view.height = h;
                        if (!s->mapped)
                          return;
                        if (s->initial)
                          {
                            s->initial = false;
                            s->fit (false);
                          }
                        else
                          s->update ();
                      }),
        this);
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
  draw (const paint_context &ctx) const
  {
    auto *cr = ctx.cr;
    cairo_set_source_rgb (cr, .14, .17, .19);
    cairo_paint (cr);
    for (const auto &tile : view.tiles ())
      {
        const auto xy = tile.corner;
        auto it = tiles.images.find (tile.id);
        if (it != tiles.images.end () && it->second)
          _draw (cr, it->second, xy.x, xy.y, tile.side);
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
    cairo_set_line_width (cr, 2);
    cairo_set_source_rgb (cr, .3, .92, .85);
    for (std::size_t i = 0; i < areas.size (); ++i)
      if (files::read (all_areas) || files::read (regions) == i)
        outline (cr, areas[i].value);
    cairo_set_source_rgb (cr, .92, .86, .36);
    if (draft && (draft->name.empty () || files::read (outlines)))
      outline (cr, *draft);
    if (pin)
      {
        const auto xy = view.project (*pin);
        cairo_arc (cr, xy.x, xy.y, 7, 0, 2 * std::numbers::pi);
        cairo_stroke (cr);
      }
    cairo_set_source_rgb (cr, .38, .72, .99);
    for (const auto &part : track)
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
    for (const auto &marker : markers)
      {
        const auto p = marker.position;
        const auto selected = std::ranges::any_of (
            marker.versions,
            [&] (auto id) { return browse.selection ().contains (id); });
        if (const auto it = thumbs.images.find (marker.versions.front ());
            it != thumbs.images.end () && it->second)
          _draw (cr, it->second, p.x - 28, p.y - 64, 56);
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
      caption ("© OpenStreetMap contributors", ctx.height - 10);
  }
};

map_view::map_view (catalog_store &store, edit_events &events,
                    browse_session &browse, work_queue &workers,
                    thumb_table::loader load)
    : data (std::make_shared<state> (store, events, browse, workers,
                                     std::move (load)))
{
  data->attach ();
}

map_view::~map_view () = default;
GtkWidget *
map_view::widget () const
{
  return data->root;
}
GtkWidget *
map_view::canvas () const
{
  return data->canvas;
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
bool
map_view::busy () const
{
  return data->busy () || data->strip->busy ();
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
