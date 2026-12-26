/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/geo.h"
#include "ui/libs/collect.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <glib/gi18n.h>

namespace dt::collections
{
namespace
{
using namespace std::chrono;
struct strip
{
  std::shared_ptr<controller> state;
  GtkWidget *area = gtk_drawing_area_new ();
  std::uint64_t generation = 0;
  struct histogram
  {
    collection_counts all, filtered;
  };
  std::optional<job<histogram>> data;
  gtk::wakeup ready{ [this] { load (); } };
  histogram times;
  int zoom = 0;
  double pointer = 0;
  std::optional<int> start;
  double pressed = 0;
  sys_time<minutes> origin{};
  struct bin
  {
    std::size_t all = 0, filtered = 0;
  };
  std::map<int, bin> bars;
  std::optional<int> first, last;
  bool inside = false;
  gtk::source pan;
  static constexpr std::array widths{ 10, 1, 4, 1, 5, 1, 2 };
  static constexpr std::array units{ 0, 1440, 1440, 120, 60, 3, 1 };
  static constexpr std::array resolution{ 7, 10, 10, 13, 13, 16, 16 };

  explicit strip (desk &d) : state (session (d))
  {
    gtk_widget_set_hexpand (area, true);
    gtk_widget_set_vexpand (area, true);
    zoom = d.settings ().get (level);
  }
  static inline const setting<int> level{
    "plugins/lighttable/timeline", "last_zoom", "", 0, 0, 6
  };

  int
  index (double x) const
  {
    return int (std::floor ((x - 2 * std::floor (x / 122)) / widths[zoom]));
  }
  sys_time<minutes>
  at (int i) const
  {
    if (zoom)
      return origin + minutes (i * units[zoom]);
    return sys_days (year_month_day (floor<days> (origin)) + months (i));
  }
  std::string
  stamp (int i) const
  {
    return std::format ("{:%Y:%m:%d %H:%M}", at (i))
        .substr (0, resolution[zoom]);
  }

  void
  rebuild (sys_time<minutes> focus)
  {
    const auto date = year_month_day (floor<days> (focus));
    if (zoom == 0)
      origin = sys_days (date.year () / January / 1);
    else if (zoom <= 2)
      {
        const auto m = unsigned (date.month ()) - 1;
        origin = sys_days (date.year ()
                           / month (1 + (zoom == 1 ? m / 4 * 4 : m)) / 1);
      }
    else if (zoom == 3)
      origin = floor<days> (focus) - days ((unsigned (date.day ()) - 1) % 10);
    else if (zoom == 4)
      origin = floor<days> (focus);
    else if (zoom == 5)
      origin = floor<duration<int, std::ratio<21600>>> (focus);
    else
      origin = floor<hours> (focus);
    bars.clear ();
    first.reset ();
    last.reset ();
    for (const auto &[time, count] : times.all)
      {
        if (time.size () < 16)
          continue;
        const auto y = year (std::stoi (time.substr (0, 4)));
        const auto m = month (unsigned (std::stoi (time.substr (5, 2))));
        const auto d = day (unsigned (std::stoi (time.substr (8, 2))));
        const auto t = sys_days (y / m / d)
                       + hours (std::stoi (time.substr (11, 2)))
                       + minutes (std::stoi (time.substr (14, 2)));
        const int k = zoom ? int (std::floor (double ((t - origin).count ())
                                              / units[zoom]))
                           : int ((y / m - date.year () / January).count ());
        bars[k].all += count;
        if (auto it = times.filtered.find (time); it != times.filtered.end ())
          {
            bars[k].filtered += it->second;
            if (!first)
              first = k;
            last = k;
          }
      }
    gtk_widget_queue_draw (area);
  }

  void
  load ()
  {
    auto ready_data = take_finished (data);
    if (!ready_data || generation != state->owner.browse ().generation ())
      return;
    times = ready_data->get ();
    times.all.erase ("");
    if (!times.all.empty ())
      {
        auto date = times.all.begin ()->first;
        date[4] = date[7] = '-';
        date[10] = 'T';
        rebuild (bars.empty () ? floor<minutes> (geo::parse_time (date, "UTC"))
                               : origin);
      }
    else
      {
        bars.clear ();
        gtk_widget_queue_draw (area);
      }
  }

  void
  update ()
  {
    auto &d = state->owner;
    gtk_widget_set_visible (area, !d.table () || d.table ()->culling () == 0);
    if (generation == d.browse ().generation ())
      return;
    generation = d.browse ().generation ();
    if (data)
      data->cancel ();
    data = d.workers ().submit (
        [file = d.store ().file (),
         q = d.browse ().filter ()] (std::stop_token stop)
          {
            check_canceled (stop);
            auto store = catalog_store::read_only (file);
            return histogram{ count_values (store, {}, property::time),
                              count_values (store, q, property::time) };
          },
        ready.remote ());
  }

  int
  position (int i) const
  {
    const auto x = i * widths[zoom];
    return x + 2 * int (std::floor (x / 120.));
  }
  int
  edge_direction () const
  {
    return pointer < 10                                 ? -1
           : pointer > gtk_widget_get_width (area) - 10 ? 1
                                                        : 0;
  }

  void
  move (int direction)
  {
    if (bars.empty () || !direction)
      return;
    const auto previous = origin;
    const auto date = year_month_day (floor<days> (origin));
    const auto target
        = zoom <= 2
              ? sys_time<minutes> (sys_days (date
                                             + months (direction
                                                       * (zoom == 0   ? 12
                                                          : zoom == 1 ? 4
                                                                      : 1))))
              : at (direction * 120 / widths[zoom]);
    if (target < sys_days (year (1) / January / 1)
        || target >= sys_days (year (10000) / January / 1))
      return;
    rebuild (target);
    // the first endpoint denotes the same instant after the strip has panned
    if (start)
      *start += zoom ? int ((previous - origin).count () / units[zoom])
                     : -12 * direction;
  }

  void
  motion (double x)
  {
    pointer = x;
    inside = true;
    const int dir = edge_direction ();
    if (!dir)
      pan = {};
    else if (!pan)
      {
        pan = gtk::every (400,
                          [this]
                            {
                              move (edge_direction ());
                              return true;
                            });
      }
    const bool edge = first
                      && (std::abs (x - position (*first)) < 2
                          || std::abs (x - position (*last + 1)) < 2);
    gtk_widget_set_cursor_from_name (area, edge ? "ew-resize" : "default");
    gtk_widget_queue_draw (area);
  }
  void
  mark (bool begin, bool reset = false)
  {
    if (bars.empty ())
      return;
    const int i = index (pointer);
    if (begin)
      {
        start = i;
        pressed = pointer;
        if (first && std::abs (pointer - position (*first)) < 2)
          start = *last;
        if (last && std::abs (pointer - position (*last + 1)) < 2)
          start = *first;
        move (edge_direction ());
        gtk_widget_queue_draw (area);
        return;
      }
    if (!start)
      return;
    auto q = state->current ();
    if (reset)
      q.rules.clear ();
    if (!q.rules.empty ())
      if (auto *test
          = std::get_if<collection_test> (&q.rules.back ().condition);
          test
          && (rule_text (*test).empty () || test->value == "%"
              || (q.rules.back ().mode == rule_join::intersect
                  && (test->property == property::time
                      || test->property == property::day))))
        q.rules.pop_back ();
    if (q.rules.size () < 10)
      {
        const int finish = pointer == pressed ? *start : i;
        const auto from = stamp (std::min (finish, *start)),
                   to = stamp (std::max (finish, *start));
        q.rules.push_back ({ collection_test{
            zoom < 3 ? property::day : property::time,
            from == to ? comparison::equal : comparison::between, from,
            to } });
        state->apply (std::move (q));
      }
    start.reset ();
    gtk_widget_queue_draw (area);
  }

  void
  draw (cairo_t *cr, int w, int h)
  {
    if (bars.empty ())
      return;
    const int width = widths[zoom];
    const int final = bars.rbegin ()->first < 0
                          ? index (w)
                          : std::min (index (w), bars.rbegin ()->first);
    const int height = h - 12;
    cairo_set_font_size (cr, 10);
    for (int i = 0; i <= final; i += 120 / width)
      {
        const int x = position (i);
        cairo_set_source_rgba (cr, .1, .1, .1, .12);
        cairo_rectangle (cr, x, 0, 120, height);
        cairo_fill (cr);
        std::string label
            = stamp (i).substr (0, zoom ? resolution[zoom] - 3 : 4);
        if (zoom == 1)
          label = std::format ("({:%m}-{:%m})/{:%Y}", at (i), at (i + 119),
                               at (i));
        cairo_text_extents_t size;
        cairo_text_extents (cr, label.c_str (), &size);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_move_to (cr, x + 60 - size.width / 2, h - 2);
        cairo_show_text (cr, label.c_str ());
      }
    for (const auto &[i, counts] : bars)
      if (i >= 0 && i <= final)
        {
          auto bar = [&] (std::size_t count, double alpha)
            {
              const double extent = height * (1 - 2 / std::sqrt (count + 4.));
              cairo_set_source_rgba (cr, .32, .32, .32, alpha);
              cairo_rectangle (cr, position (i), height - extent, width,
                               extent);
              cairo_fill (cr);
            };
          bar (counts.all, .5);
          bar (counts.filtered, 1);
        }
    if (start || first)
      {
        const int a = position (start ? *start : *first);
        const int b = start ? int (pointer) : position (*last + 1);
        cairo_set_source_rgba (cr, .29, .29, .29, .5);
        cairo_rectangle (cr, a, 0, b - a, h);
        cairo_fill (cr);
      }
    if (inside)
      {
        const auto text = stamp (index (pointer));
        cairo_set_source_rgba (cr, .2, .2, .2, .8);
        cairo_rectangle (cr, pointer, 8, text.size () * 7, 15);
        cairo_rectangle (cr, pointer, 0, 1, h);
        cairo_fill (cr);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_move_to (cr, pointer + 2, 19);
        cairo_show_text (cr, text.c_str ());
      }
  }
};
}

panel_instance
timeline (desk &d)
{
  auto s = std::make_shared<strip> (d);
  auto weak = std::weak_ptr (s);
  gtk::attach<std::weak_ptr<strip>> (s->area, weak);
  gtk::draw (GTK_DRAWING_AREA (s->area),
             [weak] (GtkDrawingArea *, cairo_t *cr, int w, int h)
               {
                 if (auto self = weak.lock ())
                   self->draw (cr, w, h);
               });
  bind_input (
      s->area,
      { .drag =
            [weak] (drag_phase phase, pointer_sample point)
          {
            if (auto s = weak.lock ())
              {
                s->pointer = point.x;
                if (phase == drag_phase::begin)
                  s->mark (true);
                if (phase == drag_phase::end)
                  s->mark (false, point.modifiers & GDK_SHIFT_MASK);
                if (phase == drag_phase::cancel)
                  s->start.reset ();
                gtk_widget_queue_draw (s->area);
              }
          },
        .motion =
            [weak] (pointer_sample p)
          {
            if (auto self = weak.lock ())
              self->motion (p.x);
          },
        .leave =
            [weak]
          {
            if (auto self = weak.lock ())
              {
                self->inside = false;
                self->pan = {};
                gtk_widget_queue_draw (self->area);
              }
          },
        .secondary =
            [weak] (pointer_sample)
          {
            if (auto self = weak.lock ())
              {
                auto q = self->state->current ();
                if (q.rules.empty ())
                  return;
                if (auto *t = std::get_if<collection_test> (
                        &q.rules.back ().condition);
                    t && t->property == property::time)
                  {
                    q.rules.pop_back ();
                    self->state->apply (std::move (q));
                  }
              }
          },
        .scroll =
            [weak] (pointer_sample p, double dx, double dy)
          {
            if (auto self = weak.lock (); self && !self->bars.empty ())
              {
                const int direction
                    = std::abs (dx) > std::abs (dy) ? int (dx) : int (dy);
                if (p.modifiers & GDK_CONTROL_MASK)
                  {
                    const auto focus = self->at (self->index (p.x));
                    self->zoom = std::clamp (self->zoom - direction, 0, 6);
                    self->state->owner.settings ().set (strip::level,
                                                        self->zoom);
                    self->rebuild (focus);
                  }
                else
                  {
                    self->move (direction
                                * (p.modifiers & GDK_SHIFT_MASK ? 2 : 1));
                  }
              }
            return true;
          },
        .discrete = true });
  return { s->area, s, [view = s.get ()] { view->update (); } };
}

void
timeline_mark (desk &d, bool start)
{
  if (auto *w = d.panels ().widget ("timeline"))
    if (auto state = gtk::attached<std::weak_ptr<strip>> (w)->lock ())
      state->mark (start);
}
}
