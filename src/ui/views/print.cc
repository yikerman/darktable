/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/print.hpp"
#include "ui/dtgtk/thumbtable.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/presenter.hpp"
#include "ui/libs/print_settings.hpp"
#include "ui/libs/utility.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace
{
using namespace printing;

struct canvas_map
{
  double left, top, scale;

  canvas_map (GtkWidget *canvas, const geometry &page, int padding)
  {
    const auto w = gtk_widget_get_width (canvas),
               h = gtk_widget_get_height (canvas);
    scale = std::min (std::max (1, w - padding) / page.width,
                      std::max (1, h - padding) / page.height);
    left = (w - page.width * scale) / 2;
    top = (h - page.height * scale) / 2;
  }

  graphene_rect_t
  screen (rect r) const
  {
    graphene_rect_t p;
    graphene_rect_init (&p, left + r.x * scale, top + r.y * scale,
                        r.width * scale, r.height * scale);
    return p;
  }

  pixel_point
  paper (double x, double y) const
  {
    return { (x - left) / scale, (y - top) / scale };
  }
};

void
_retire (auto &work)
{
  if (work)
    work->cancel ();
  work.reset ();
}

struct proof_result
{
  std::shared_ptr<const sheet> captured;
  std::vector<preview> images;
};

struct tile
{
  std::size_t box;
  placement position;
  std::shared_ptr<GdkTexture> texture;
  pixel_rect original;
};
}

struct print_view::state : std::enable_shared_from_this<state>
{
  std::filesystem::path path;
  browse_session &browse;
  edit_events &events;
  work_queue &workers;
  std::shared_ptr<render_dispatch> engine;
  bound_target monitor;
  printing::service device;
  std::function<void (version_id, const bound_target &, bool)> simulate{};
  std::optional<version_id> initial;

  gtk::owned<GtkBox> side
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 8)));
  GtkWidget *root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget *canvas = snapshot_area (_ ("print preview"), 240, 240,
                                     [this] (GtkSnapshot *s, int, int, int)
                                       { snapshot (s); });
  GtkLabel *status = GTK_LABEL (gtk_label_new (nullptr));
  GtkBox *notice = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8));
  GtkLabel *warning = GTK_LABEL (gtk_label_new (nullptr));
  std::optional<handoff_record> reviewing;
  GtkLabel *info = GTK_LABEL (gtk_label_new ("\n"));
  std::unique_ptr<thumb_table> strip;
  std::unique_ptr<printing::controls> controls;
  std::vector<box> boxes;
  std::size_t selected = 0;
  geometry page = measure ({});
  std::shared_ptr<const sheet> accepted;
  std::vector<tile> frames;
  std::optional<job<proof_result>> loading;
  std::optional<job<std::vector<printer>>> searching;
  std::optional<job<receipt>> printing;
  gtk::wakeup arrived{ [this] { collect (); } };
  gtk::source pending{}; // the proof waits for a pause in the changes
  gtk::connections links{};
  bool mapped = false;
  // the page turns with a single photo until the layout is edited
  bool follow = false;
  bool adding_area = false;

  struct gesture
  {
    pixel_point start;
    std::optional<rect> before; // empty while drawing a new area
    bool left = false, right = false, top = false, bottom = false;
    std::optional<rect> draft{};
  };
  std::optional<gesture> drag;

  state (std::filesystem::path database, browse_session &collection,
         edit_events &events, work_queue &queue,
         std::shared_ptr<render_dispatch> engine, bound_target monitor,
         printing::service device)
      : path (std::move (database)), browse (collection), events (events),
        workers (queue), engine (std::move (engine)),
        monitor (std::move (monitor)), device (std::move (device))
  {
    g_object_ref_sink (root);
    auto *content = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10));
    gtk_widget_set_vexpand (GTK_WIDGET (content), true);
    gtk_box_append (GTK_BOX (root), GTK_WIDGET (content));
    auto *left = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
    gtk_box_append (content, GTK_WIDGET (left));
    gtk_box_append (left, canvas);

    gtk_label_set_wrap (info, true);
    gtk_widget_set_focusable (canvas, true);
    gtk_widget_set_hexpand (canvas, true);
    gtk_widget_set_vexpand (canvas, true);
    gtk_widget_set_name (canvas, "print-page");
    gtk_label_set_max_width_chars (warning, 52);
    gtk_label_set_wrap_mode (warning, PANGO_WRAP_WORD_CHAR);
    gtk_widget_set_hexpand (GTK_WIDGET (warning), true);
    gtk_box_append (notice, GTK_WIDGET (warning));
    for (auto *label : { warning, status })
      {
        gtk_label_set_xalign (label, 0);
        gtk_label_set_wrap (label, true);
      }
    gtk_box_append (GTK_BOX (root), GTK_WIDGET (notice));
    gtk_box_append (GTK_BOX (root), GTK_WIDGET (status));
    gtk_widget_set_name (GTK_WIDGET (notice), "print-uncertain");
    gtk_widget_set_name (GTK_WIDGET (status), "print-status");
    gtk_widget_add_css_class (GTK_WIDGET (notice), "error");
    gtk_widget_set_visible (GTK_WIDGET (notice), false);
  }

  void
  mount (std::optional<entry> host)
  {
    if (host)
      {
        initial = host->image;
        simulate = std::move (host->show);
        gtk_label_set_wrap_mode (status, PANGO_WRAP_WORD_CHAR);
        gtk_box_append (side.get (), GTK_WIDGET (info));
        gtk::owned<GtkWidget> message = gtk::hold (GTK_WIDGET (status));
        gtk_box_remove (GTK_BOX (root), message.get ());
        gtk_box_append (side.get (), message.get ());
      }
    else
      {
        gtk_widget_set_size_request (GTK_WIDGET (side.get ()), 360, -1);
        auto *content = GTK_BOX (gtk_widget_get_first_child (root));
        gtk_box_append (
            GTK_BOX (gtk_widget_get_first_child (GTK_WIDGET (content))),
            GTK_WIDGET (info));
        gtk_box_append (content, GTK_WIDGET (side.get ()));
      }
    auto store = catalog_store::read_only (path);
    controls = std::make_unique<printing::controls> (
        side.get (), style_names (store),
        [weak = weak_from_this ()] (action a)
          {
            if (auto s = weak.lock (); s && s->mapped)
              s->command (a);
          },
        host.transform ([] (const entry &e) { return e.config; }));
    gtk::attach<panel_instance> (
        side.get (),
        panel_instance{
            .widget = GTK_WIDGET (side.get ()),
            .reset =
                [weak = weak_from_this ()]
              {
                if (auto s = weak.lock (); s && s->mapped)
                  s->command (action::reset);
              },
            .presets
            = { .kind = "print",
                .capture =
                    [weak = weak_from_this ()]
                  {
                    if (auto s = weak.lock ())
                      return s->controls->capture_preset (s->boxes);
                    return std::string{};
                  },
                .apply =
                    [weak = weak_from_this ()] (const std::string &value)
                  {
                    if (auto s = weak.lock (); s && s->mapped)
                      s->command (action::apply, value);
                  },
                .fallbacks = controls->legacy_presets () } });
    if (host)
      controls->destinations (std::move (host->devices));
    const auto answer = [&] (const char *label, handoff_status outcome)
      {
        files::button (notice, label,
                       [weak = weak_from_this (), outcome]
                         {
                           if (auto s = weak.lock (); s && s->mapped)
                             s->settle (outcome);
                         });
      };
    answer (_ ("it was printed"), handoff_status::delivered);
    answer (_ ("it was not printed"), handoff_status::undelivered);
    if (!host)
      filmstrip ();
    bind_input (root, { .key = [this] (guint key, GdkModifierType mods)
                          {
                            if (key != GDK_KEY_p || mods != GDK_CONTROL_MASK)
                              return false;
                            command (action::print);
                            return true;
                          } });
    bind_input (
        canvas,
        { .drag
          = [this] (drag_phase phase, pointer_sample p) { move (phase, p); },
          .secondary = [this] (pointer_sample p) { discard (p); },
          .key =
              [this] (guint key, GdkModifierType mods)
            {
              if (mods || drag || printing)
                return false;
              if (key == GDK_KEY_Escape && adding_area)
                {
                  arm_area (false);
                  sync ();
                  return true;
                }
              if (boxes.empty ())
                return false;
              if (key == GDK_KEY_Delete)
                command (action::remove);
              else if (key == GDK_KEY_Left || key == GDK_KEY_Right)
                {
                  selected = (selected
                              + (key == GDK_KEY_Right ? 1 : boxes.size () - 1))
                             % boxes.size ();
                  sync ();
                }
              else
                return false;
              return true;
            } });
    bind_transfer (
        canvas,
        [this] (transfer_payload payload, std::optional<drop_point> p)
          {
            if (!mapped || printing || drag || !p)
              return false;
            const auto *drop = std::get_if<version_transfer> (&payload);
            if (!drop || drop->session.value != browse.generation ()
                || drop->versions.empty ())
              return false;
            const auto point = canvas_map (canvas, page, simulate ? 0 : 36)
                                   .paper (p->x, p->y);
            selected = hit (point);
            return insert (drop->versions.front (), point);
          });
    links.push_back (gtk::connect (
        root, "map",
        [this]
          {
            mapped = true;
            if (auto id = std::exchange (initial, {}))
              insert (*id);
            else
              {
                command (boxes.empty () ? action::select : action::preview);
                if (!simulate && controls->remembers_printer ())
                  command (action::discover);
              }
            review ();
          }));
    links.push_back (gtk::connect (root, "unmap", [this] { stop (); }));
    availability ();
  }

  ~state ()
  {
    stop ();
    links.clear ();
    unbind_input (canvas);
    unbind_input (root);
    unbind_transfer (canvas);
    if (strip)
      unbind_transfer (strip->widget ());
    strip.reset ();
    controls.reset ();
    gtk::detach<snapshot_draw> (canvas);
    g_object_unref (root);
  }

  void
  filmstrip ()
  {
    if (strip)
      {
        unbind_transfer (strip->widget ());
        gtk_box_remove (GTK_BOX (root), strip->widget ());
        strip.reset ();
      }
    strip = std::make_unique<thumb_table> (
        browse, workers,
        [path = path, engine = engine, monitor = monitor] (
            const browse_page &rows, int size, std::stop_token stop)
          {
            auto db = catalog_store::read_only (path);
            return render_thumbnail (capture_thumbnail (db, rows, 0,
                                                        thumbnail_kind::edited,
                                                        size, monitor),
                                     stop, engine);
          },
        [weak = weak_from_this ()] (version_id id)
          {
            auto s = weak.lock ();
            if (!s || !s->mapped || s->printing)
              return;
            // a single photo needs no selection to be replaced
            if (s->boxes.size () == 1)
              s->selected = 0;
            s->insert (id);
          });
    strip->filmstrip (7);
    gtk_box_append (GTK_BOX (root), strip->widget ());
    bind_transfer (
        strip->widget (), {},
        [this] () -> std::optional<transfer_payload>
          {
            auto targets = browse.freeze (false);
            if (targets.versions.empty ())
              return {};
            return version_transfer{ session_id{ targets.generation },
                                     std::move (targets.versions) };
          });
  }

  void
  review ()
  {
    if (reviewing)
      return;
    try
      {
        auto db = catalog_store::read_only (path);
        for (auto &record : unresolved_handoffs (db))
          if (record.status == handoff_status::unknown
              && record.request.destination.starts_with ("cups:"))
            {
              reviewing = std::move (record);
              const auto &request = reviewing->request;
              g_autofree auto *text = g_strdup_printf (
                  _ ("check the print queue before printing again - %s (%s)"),
                  request.destination.c_str () + 5, request.key.c_str ());
              g_autofree auto *valid = g_utf8_make_valid (text, -1);
              gtk_label_set_text (warning, valid);
              break;
            }
        gtk_widget_set_visible (GTK_WIDGET (notice), reviewing.has_value ());
      }
    catch (const std::exception &e)
      {
        message (e.what ());
      }
  }

  // confirm only the receipt the user inspected. new submissions can arrive
  // while the question is on screen
  void
  settle (handoff_status outcome)
  {
    if (printing || !reviewing)
      return;
    try
      {
        auto db = catalog_store::existing (path);
        confirm_handoff (db, *reviewing, outcome);
        reviewing.reset ();
        gtk_widget_set_visible (GTK_WIDGET (notice), false);
      }
    catch (const std::exception &e)
      {
        message (e.what ());
      }
    review ();
  }

  void
  message (const char *text)
  {
    g_autofree char *valid = g_utf8_make_valid (text, -1);
    gtk_label_set_text (status, valid);
  }

  void
  arm_area (bool armed)
  {
    adding_area = armed;
    gtk_widget_set_cursor_from_name (canvas, armed ? "crosshair" : nullptr);
  }

  void
  revert ()
  {
    if (!drag)
      return;
    if (drag->before)
      boxes[selected].area = *drag->before;
    drag.reset ();
  }

  void
  stop ()
  {
    if (std::exchange (mapped, false))
      try
        {
          controls->save ();
        }
      catch (const std::exception &e)
        {
          g_warning ("cannot save print settings - %s", e.what ());
        }
    pending = {};
    revert ();
    arm_area (false);
    cancel_transfer (canvas);
    _retire (loading);
    _retire (searching);
    _retire (printing);
    frames.clear ();
    accepted.reset ();
  }

  bool
  busy () const
  {
    return pending || loading || searching || printing;
  }

  void
  availability ()
  {
    controls->availability (
        accepted && pdf_available (), device.discover && device.submit,
        bool (searching), bool (printing), busy () || adding_area,
        simulate && accepted && accepted->plan.color.printer
            && selected < boxes.size () && boxes[selected].version);
    if (strip)
      gtk_widget_set_sensitive (strip->widget (), !printing);
    gtk_widget_queue_draw (canvas);
  }

  void
  collect ()
  {
    const auto held = shared_from_this ();
    if (!mapped)
      return;
    // each failure is its own, one call can stand for several results
    try
      {
        poll ();
      }
    catch (const job_canceled &)
      {
        message (_ ("canceled"));
        arrived ();
      }
    catch (const std::exception &e)
      {
        message (e.what ());
        arrived ();
      }
    if (mapped)
      availability ();
  }

  void
  poll ()
  {
    if (auto done = take_finished (searching))
      {
        auto devices = done->get ();
        if (devices.empty ())
          message (_ ("no printers found"));
        controls->destinations (std::move (devices));
        invalidate ();
      }
    if (auto done = take_finished (loading))
      {
        auto proof = done->get ();
        if (std::exchange (follow, false) && proof.images.size () == 1)
          if (const auto &photo = proof.images.front ().original;
              controls->orient (photo.width > photo.height))
            {
              invalidate ();
              arrived ();
              return;
            }
        std::vector<tile> textures;
        for (const auto &item : proof.images)
          textures.push_back ({ item.box,
                                item.position,
                                { frame_texture (item.frame), g_object_unref },
                                item.original });
        accepted = std::move (proof.captured);
        frames = std::move (textures);
        sync ();
        message (!pdf_available () ? _ ("PDF printing is unavailable")
                 : !device.submit  ? _ ("CUPS is unavailable - preview only")
                 : std::ranges::any_of (proof.images, &preview::narrow)
                     ? _ ("profile gamut is smaller than the printer gamut")
                 : page.limited
                     ? _ ("printer limits increased the page margins")
                     : _ ("proof ready"));
      }
    if (auto done = take_finished (printing))
      {
        const auto receipt = done->get ();
        switch (receipt.status)
          {
          case handoff_status::unknown:
            review ();
            message (_ ("printer acknowledgment unavailable"));
            break;
          case handoff_status::undelivered:
            message (_ ("print job was not submitted"));
            break;
          case handoff_status::delivered:
            message (receipt.recorded.empty ()
                         ? _ ("job accepted - could not update the catalog")
                         : _ ("job accepted by print queue"));
            if (!receipt.recorded.empty ())
              events.publish (catalog_change{ receipt.recorded });
            break;
          }
      }
  }

  void
  sync ()
  {
    availability ();
    const bool active = selected < boxes.size ();
    controls->selection (active ? &boxes[selected] : nullptr, page);
    if (active)
      {
        const auto p = physical (page, boxes[selected].area);
        auto text
            = std::format ("{} / {}    {:.1f} × {:.1f} mm\n", selected + 1,
                           boxes.size (), p.width, p.height);
        if (const auto tile = std::ranges::find (frames, selected, &tile::box);
            tile != frames.end ())
          {
            const auto full = tile->original;
            const auto size = place (page, boxes[selected], full).image;
            text += std::format ("{} × {} px    {:.1f}%", full.width,
                                 full.height,
                                 size.width * 100. * controls->read_page ().dpi
                                     / (25.4 * full.width));
          }
        gtk_label_set_text (info, text.c_str ());
      }
    else
      gtk_label_set_text (info, "\n");
    gtk_widget_queue_draw (canvas);
  }

  void
  invalidate ()
  {
    _retire (loading);
    pending = {};
    accepted.reset ();
    frames.clear ();
    availability ();
    page = measure (controls->read_page ());
    sync ();
    if (std::ranges::none_of (boxes, [] (const box &b)
                                { return b.version.has_value (); }))
      {
        message (_ ("select a photograph in the filmstrip"));
        return;
      }
    pending = gtk::after (80,
                          [this]
                            {
                              try
                                {
                                  prepare ();
                                }
                              catch (const std::exception &e)
                                {
                                  message (e.what ());
                                }
                              availability ();
                            });
    availability ();
  }

  void
  prepare ()
  {
    auto plan = controls->read_layout (boxes);
    const auto edge = std::clamp (std::max (gtk_widget_get_width (canvas),
                                            gtk_widget_get_height (canvas))
                                      * gtk_widget_get_scale_factor (canvas),
                                  512, 2048);
    message (_ ("preparing print proof"));
    loading = workers.submit (
        [plan = std::move (plan), path = path, engine = engine,
         monitor = monitor, edge] (std::stop_token stop) mutable
          {
            auto db = catalog_store::read_only (path);
            auto images
                = std::make_shared<const sheet> (capture (db, plan (), stop));
            return proof_result{ images, proof (*images, monitor, edge,
                                                *engine, stop) };
          },
        arrived.remote ());
    if (!loading)
      throw std::runtime_error (_ ("image queue closed"));
  }

  void
  print ()
  {
    if (!accepted || printing || searching)
      return;
    const auto ticket = controls->destination (*accepted);
    g_autofree char *uuid = g_uuid_string_random ();
    printing = workers.submit (
        [path = path, device = device, ticket, key = std::string (uuid),
         sheet = accepted, engine = engine] (std::stop_token stop)
          {
            auto db = catalog_store::existing (path);
            return submit (db, device, key, ticket, *sheet, *engine, stop);
          },
        arrived.remote ());
    if (!printing)
      throw std::runtime_error (_ ("print queue closed"));
    message (_ ("preparing print document"));
    availability ();
  }

  version_info
  version (version_id id) const
  {
    const auto i = browse.position (id);
    if (!i)
      throw std::invalid_argument (_ ("photo left the current collection"));
    const auto row = browse.page (*i, 1).rows.front ();
    return { row.id, row.source, row.head };
  }

  bool
  insert (version_id id, std::optional<pixel_point> at = {})
  {
    try
      {
        auto v = version (id);
        if (selected < boxes.size ())
          boxes[selected].version = v;
        else
          {
            rect bounds{ .25, .25, .5, .5 };
            if (at)
              {
                const auto &r = page.printable;
                bounds.x = std::clamp ((at->x - r.x) / r.width - .25, 0., .5);
                bounds.y = std::clamp ((at->y - r.y) / r.height - .25, 0., .5);
              }
            else if (boxes.empty ())
              bounds = { 0, 0, 1, 1 };
            selected = boxes.size ();
            boxes.push_back ({ v, bounds });
          }
        follow
            = boxes.size () == 1 && boxes.front ().area == rect{ 0, 0, 1, 1 };
        invalidate ();
        return true;
      }
    catch (const std::exception &e)
      {
        message (e.what ());
        return false;
      }
  }

  void
  command (action what, const std::string &preset = {})
  {
    try
      {
        if (what == action::cancel)
          {
            revert ();
            arm_area (false);
            if (printing)
              printing->cancel ();
            pending = {};
            _retire (loading);
            _retire (searching);
            message (printing ? _ ("canceling print") : _ ("canceled"));
            sync ();
            return;
          }
        if (printing)
          return;
        revert ();
        arm_area (false);
        switch (what)
          {
          case action::discover:
            if (!searching && device.discover)
              {
                searching
                    = workers.submit (device.discover, arrived.remote ());
                if (!searching)
                  throw std::runtime_error (_ ("printer queue closed"));
                message (_ ("finding printers"));
                availability ();
              }
            return;
          case action::proof:
            if (simulate && accepted && accepted->plan.color.printer
                && selected < boxes.size () && boxes[selected].version)
              {
                const auto &color = accepted->plan.color;
                simulate (boxes[selected].version->id, *color.printer,
                          color.image.has_value ());
              }
            return;
          case action::print:
            print ();
            return;
          case action::grid:
            gtk_widget_queue_draw (canvas);
            return;
          case action::select:
            {
              std::vector<version_info> photos;
              for (auto id : browse.freeze (false).versions)
                photos.push_back (version (id));
              boxes = arrange (photos, page);
              selected = 0;
              follow = boxes.size () == 1;
              break;
            }
          case action::area:
            arm_area (true);
            gtk_widget_grab_focus (canvas);
            availability ();
            return;
          case action::apply:
            controls->apply_preset (preset, boxes);
            selected = 0;
            follow = false;
            break;
          case action::reset:
            controls->reset ();
            boxes.resize (std::min<std::size_t> (boxes.size (), 1));
            for (auto &b : boxes)
              b = { b.version, { 0, 0, 1, 1 } };
            selected = 0;
            follow = true;
            break;
          case action::add:
            if (browse.anchor ())
              {
                selected = boxes.size ();
                insert (*browse.anchor ());
              }
            return;
          case action::remove:
            if (selected < boxes.size ())
              boxes.erase (boxes.begin () + selected);
            if (selected && selected >= boxes.size ())
              --selected;
            break;
          case action::clear:
            boxes.clear ();
            selected = 0;
            break;
          case action::full:
            if (selected < boxes.size ())
              boxes[selected].area = { 0, 0, 1, 1 };
            break;
          case action::position:
            if (selected < boxes.size ())
              controls->position (boxes[selected], page);
            break;
          default:
            follow = false;
          }
        invalidate ();
      }
    catch (const std::exception &e)
      {
        message (e.what ());
      }
  }

  void
  discard (pointer_sample p)
  {
    if (printing || !mapped || drag)
      return;
    const auto at
        = hit (canvas_map (canvas, page, simulate ? 0 : 36).paper (p.x, p.y));
    if (at == boxes.size ())
      return;
    selected = at;
    if (!boxes[at].version)
      {
        command (action::remove);
        return;
      }
    boxes[at].version.reset ();
    invalidate ();
  }

  std::size_t
  hit (pixel_point p) const
  {
    for (auto n = boxes.size (); n > 0; --n)
      {
        const auto r = physical (page, boxes[n - 1].area);
        if (p.x >= r.x && p.x <= r.x + r.width && p.y >= r.y
            && p.y <= r.y + r.height)
          return n - 1;
      }
    return boxes.size ();
  }

  void
  move (drag_phase phase, pointer_sample sample)
  {
    if (printing || !mapped)
      return;
    const canvas_map map (canvas, page, simulate ? 0 : 36);
    const auto point = map.paper (sample.x, sample.y);
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (canvas);
        if (!adding_area)
          selected = hit (point);
        sync ();
        if (adding_area || selected == boxes.size ())
          {
            drag.emplace (point);
            return;
          }
        if (sample.modifiers == GDK_CONTROL_MASK)
          {
            if (!selected)
              return;
            std::swap (boxes[selected], boxes[selected - 1]);
            --selected;
            command (action::preview);
            return;
          }
        const auto &box = boxes[selected];
        const auto r = physical (page, box.area);
        const double tx = std::min (10 / map.scale, r.width / 3);
        const double ty = std::min (10 / map.scale, r.height / 3);
        drag.emplace (point, box.area, point.x <= r.x + tx,
                      point.x >= r.x + r.width - tx, point.y <= r.y + ty,
                      point.y >= r.y + r.height - ty);
        return;
      }
    if (!drag)
      return;
    if (phase == drag_phase::cancel)
      {
        revert ();
        arm_area (false);
        sync ();
        return;
      }

    const auto &r = page.printable;
    const double pitch = controls->spacing (true);
    if (!drag->before)
      {
        drag->draft = draw (drag->start, point, pitch);
        if (phase == drag_phase::end)
          {
            const auto area = drag->draft;
            drag.reset ();
            arm_area (false);
            if (area)
              {
                selected = boxes.size ();
                boxes.push_back ({ {}, *area });
                follow = false;
                command (action::preview);
                return;
              }
          }
        availability ();
        return;
      }
    auto &current = boxes[selected].area;
    const auto before = *drag->before;
    const auto axis = [pitch] (double at, double span, double delta,
                               double length, bool low, bool high)
      {
        const auto snap = [&] (double value)
          {
            return pitch ? std::round (value * length / pitch) * pitch / length
                         : value;
          };
        double first = at, end = at + span;
        if (low)
          first = std::clamp (snap (at + delta), 0.,
                              end - std::min (span, .005));
        else if (high)
          end = std::clamp (snap (end + delta), first + std::min (span, .005),
                            1.);
        else
          first = std::clamp (snap (at + delta), 0., 1. - span);
        return std::pair{ first, low || high ? end - first : span };
      };
    auto dx = (point.x - drag->start.x) / r.width,
         dy = (point.y - drag->start.y) / r.height;
    const bool horizontal = drag->left || drag->right,
               vertical = drag->top || drag->bottom;
    // a corner keeps the proportions of its area
    if (horizontal && vertical)
      dy = (drag->left == drag->top ? 1 : -1) * dx * before.height
           / before.width;
    const auto [x, w]
        = axis (before.x, before.width, dx, r.width, drag->left, drag->right);
    const auto [y, h] = axis (before.y, before.height, dy, r.height, drag->top,
                              drag->bottom);
    if (horizontal || !vertical)
      {
        current.x = x;
        current.width = w;
      }
    if (vertical || !horizontal)
      {
        current.y = y;
        current.height = h;
      }
    sync ();
    if (phase == drag_phase::end)
      {
        const bool changed = current != before;
        drag.reset ();
        if (changed)
          command (action::preview);
      }
  }

  std::optional<rect>
  draw (pixel_point from, pixel_point point, double pitch) const
  {
    constexpr double smallest = 5; // mm. a click on the paper is not an area
    const auto &r = page.printable;
    const auto axis = [&] (double a, double b, double start, double length)
      {
        const auto place = [&] (double p)
          {
            p -= start;
            return std::clamp (pitch ? std::round (p / pitch) * pitch : p, 0.,
                               length);
          };
        const auto [low, high] = std::minmax ({ place (a), place (b) });
        return std::pair{ low / length, (high - low) / length };
      };
    const auto [x, w] = axis (from.x, point.x, r.x, r.width);
    const auto [y, h] = axis (from.y, point.y, r.y, r.height);
    if (w * r.width >= smallest && h * r.height >= smallest)
      return rect{ x, y, w, h };
    return {};
  }

  void
  snapshot (GtkSnapshot *snapshot)
  {
    const canvas_map map (canvas, page, simulate ? 0 : 36);
    const auto paper = map.screen ({ 0, 0, page.width, page.height });
    const GdkRGBA page_color{ .9f, .9f, .9f, 1 };
    gtk_snapshot_append_color (snapshot, &page_color, &paper);
    for (const auto &tile : frames)
      {
        const auto clip = map.screen (tile.position.clip);
        const auto image = map.screen (tile.position.image);
        gtk_snapshot_push_clip (snapshot, &clip);
        gtk_snapshot_append_texture (snapshot, tile.texture.get (), &image);
        gtk_snapshot_pop (snapshot);
      }
    cairo_t *cr = gtk_snapshot_append_cairo (snapshot, &paper);
    cairo_translate (cr, map.left, map.top);
    cairo_scale (cr, map.scale, map.scale);
    cairo_set_line_width (cr, 1. / map.scale);
    const auto &r = page.printable;
    cairo_set_source_rgba (cr, .12, .12, .12, .45);
    cairo_rectangle (cr, r.x, r.y, r.width, r.height);
    cairo_stroke (cr);
    const double step = controls->spacing (false);
    if (step * map.scale >= 2)
      {
        for (double x = r.x + step; x < r.x + r.width; x += step)
          {
            cairo_move_to (cr, x, r.y);
            cairo_line_to (cr, x, r.y + r.height);
          }
        for (double y = r.y + step; y < r.y + r.height; y += step)
          {
            cairo_move_to (cr, r.x, y);
            cairo_line_to (cr, r.x + r.width, y);
          }
        cairo_stroke (cr);
      }
    const auto outline = [&] (rect area, bool active, bool empty)
      {
        const auto b = physical (page, area);
        cairo_set_source_rgba (cr, .4, .4, .4, active ? 1 : .8);
        cairo_rectangle (cr, b.x, b.y, b.width, b.height);
        if (empty)
          {
            cairo_move_to (cr, b.x, b.y);
            cairo_line_to (cr, b.x + b.width, b.y + b.height);
            cairo_move_to (cr, b.x + b.width, b.y);
            cairo_line_to (cr, b.x, b.y + b.height);
          }
        cairo_stroke (cr);
        if (active)
          {
            const double d = 4. / map.scale;
            for (double x : { b.x, b.x + b.width })
              for (double y : { b.y, b.y + b.height })
                cairo_rectangle (cr, x - d, y - d, 2 * d, 2 * d);
            cairo_fill (cr);
          }
      };
    for (std::size_t i = 0; i < boxes.size (); ++i)
      {
        if (!drag && boxes[i].version && boxes.size () == 1
            && boxes[i].area == rect{ 0, 0, 1, 1 })
          continue;
        outline (boxes[i].area, i == selected && !(drag && drag->draft),
                 !boxes[i].version);
      }
    if (drag && drag->draft)
      outline (*drag->draft, true, true);
    cairo_destroy (cr);
  }
};

print_view::print_view (std::filesystem::path database, browse_session &browse,
                        edit_events &events, work_queue &queue,
                        std::shared_ptr<render_dispatch> engine,
                        bound_target monitor, printing::service device,
                        std::optional<entry> host)
    : data (std::make_shared<state> (std::move (database), browse, events,
                                     queue, std::move (engine),
                                     std::move (monitor), std::move (device)))
{
  data->mount (std::move (host));
}

print_view::~print_view () = default;

GtkWidget *
print_view::tools () const
{
  return GTK_WIDGET (data->side.get ());
}

void
print_view::select (version_id id)
{
  if (!data->mapped || data->printing || data->boxes.size () != 1)
    return;
  data->selected = 0;
  data->insert (id);
}

GtkWidget *
print_view::widget () const
{
  return data->root;
}
bool
print_view::busy () const
{
  return data->busy () || (data->strip && data->strip->busy ());
}

void
print_view::refresh ()
{
  if (data->strip)
    data->strip->refresh ();
  if (!data->mapped || data->printing)
    return;
  for (auto &photo : data->boxes)
    if (photo.version && data->browse.position (photo.version->id))
      photo.version = data->version (photo.version->id);
  data->command (action::preview);
}

void
print_view::set_monitor (bound_target monitor)
{
  data->monitor = std::move (monitor);
  if (data->strip)
    data->filmstrip ();
  if (data->mapped)
    data->command (action::preview);
}
}
