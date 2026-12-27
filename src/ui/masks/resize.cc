/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/resize.hpp"
#include "ui/bauhaus/controls.h"
#include <cmath>
#include <glib/gi18n.h>

namespace dt::masks
{
namespace
{
const setting<int> step_size{
  "masks", "path_resize_amount", N_ ("step size"), 2, 1, 200
};
const setting<int> resolution{
  "masks",
  "path_resize_resolution",
  N_ ("tracing resolution"),
  2048,
  512,
  2048,
  { { 512, "512" }, { 1024, "1024" }, { 2048, "2048" } }
};
constexpr auto unit = "path_resize_unit";
constexpr auto smoothing = "path_resize_curve_smoothing";

bool
_translated (const stroke &a, const stroke &b, float x, float y)
{
  const auto same = [=] (mask_point a, mask_point b)
    {
      return std::abs (a.x + x - b.x) < 1e-6f
             && std::abs (a.y + y - b.y) < 1e-6f;
    };
  const auto handle
      = [&] (auto a, auto b) { return a && b ? same (*a, *b) : a == b; };
  return std::ranges::equal (a.knots, b.knots,
                             [&] (const mask_knot &k, const mask_knot &l)
                               {
                                 return k.radius == l.radius
                                        && same (k.point, l.point)
                                        && handle (k.in, l.in)
                                        && handle (k.out, l.out);
                               });
}
}

resize_options
resize_options::read (const settings_store *settings)
{
  if (!settings)
    return {};
  return { settings->get (step_size),
           settings->text ("masks", unit) == "% of path size",
           { settings->get (resolution),
             settings->text ("masks", smoothing) != "sharp" } };
}

void
save_resize_options (settings_store &settings, resize_options options)
{
  settings.set (step_size, options.step);
  settings.set_text ("masks", unit,
                     options.percent ? "% of path size" : "pixels");
  settings.set (resolution, options.quality.resolution);
  settings.set_text ("masks", smoothing,
                     options.quality.smooth ? "smooth" : "sharp");
}

path_resize::~path_resize () { cancel (); }

void
path_resize::cancel ()
{
  if (auto work = std::exchange (pending, {}))
    work->cancel ();
  accept = {};
}

double
path_resize::baseline::unit (bool percent) const
{
  return percent ? path_extent (initial, domain) / 100 : 1;
}

double
path_resize::amount (std::int64_t id, const stroke &shape, pixel_rect domain,
                     bool percent)
{
  auto it = paths.find (id);
  if (it == paths.end ())
    return 0;
  auto &base = it->second;
  if (base.domain != domain || base.displayed != shape)
    {
      if (id == selected)
        cancel ();
      const auto a = base.displayed.knots.front ().point,
                 b = shape.knots.front ().point;
      const float x = b.x - a.x, y = b.y - a.y;
      if (base.domain != domain || !_translated (base.displayed, shape, x, y))
        {
          paths.erase (it);
          return 0;
        }
      drawn_shape original = std::move (base.initial);
      move_shape (original, x, y);
      base.initial = std::get<stroke> (std::move (original));
      base.displayed = shape;
    }
  return base.applied / base.unit (percent);
}

void
path_resize::request (work_queue &workers, std::int64_t id,
                      const stroke &shape, pixel_rect domain,
                      resize_options options, double value, bool relative,
                      receiver apply)
{
  amount (id, shape, domain, false);
  if (!paths.contains (id))
    paths.emplace (id, baseline{ shape, shape, domain });
  const auto &base = paths.at (id);
  const auto offset = busy () && selected == id ? wanted : base.applied;
  cancel ();
  wanted = (relative ? offset : 0) + value * base.unit (options.percent);
  selected = id;
  accept = std::move (apply);
  pending = workers.submit (
      [original = base.initial, domain, offset = wanted,
       quality = options.quality] (std::stop_token stop)
        {
          return resize_path (original, domain, offset, quality, backend::cpu,
                              stop);
        },
      done.remote ());
}

void
path_resize::finish ()
{
  if (auto work = take_finished (pending))
    {
      auto receive = std::exchange (accept, {});
      const auto id = selected;
      const auto offset = wanted;
      const auto result = work->get ();
      if (receive (result) && result)
        {
          auto &base = paths.at (id);
          base.applied = offset;
          base.displayed = *result;
        }
    }
}

void
resize_controls (GtkBox *box, resize_options options, double value,
                 std::function<void (int)> apply,
                 std::function<void (resize_options)> configure)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
  auto *slider = bauhaus::slider (
      _ ("shrink or grow"),
      { -1000, 1000, 1, 0, 0, -20, 20, options.percent ? " %" : " px" }, value,
      [apply = std::move (apply)] (drag_phase phase, double amount)
        {
          if (phase == drag_phase::end)
            apply (int (std::round (amount)));
        });
  gtk_widget_set_name (slider, "mask-resize");
  gtk_widget_set_tooltip_text (
      slider, _ ("grow or shrink the path outline\n0 restores the original "
                 "outline, including after a move"));
  gtk_widget_set_hexpand (slider, true);
  gtk_box_append (row, slider);
  auto *gear = GTK_MENU_BUTTON (gtk_menu_button_new ());
  gtk_widget_set_name (GTK_WIDGET (gear), "mask-resize-settings");
  gtk_menu_button_set_icon_name (gear, "emblem-system-symbolic");
  gtk_widget_set_tooltip_text (GTK_WIDGET (gear),
                               _ ("shrink or grow settings"));
  auto *popup = gtk_popover_new ();
  auto *settings = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  gtk_popover_set_child (GTK_POPOVER (popup), GTK_WIDGET (settings));
  gtk_menu_button_set_popover (gear, popup);
  gtk_box_append (row, GTK_WIDGET (gear));
  gtk_box_append (box, GTK_WIDGET (row));

  auto state = std::make_shared<resize_options> (options);
  auto *step = bauhaus::slider (_ (step_size.label),
                                { 1, 200, 1, 2, 0, 1, 20 }, options.step,
                                [=] (drag_phase phase, double v)
                                  {
                                    if (phase == drag_phase::end)
                                      {
                                        state->step = int (std::round (v));
                                        configure (*state);
                                      }
                                  });
  gtk_widget_set_name (step, "mask-resize-step");
  gtk_box_append (settings, step);
  gtk_box_append (settings, bauhaus::chooser (_ ("unit"),
                                              { { 0, _ ("pixels") },
                                                { 1, _ ("% of path size") } },
                                              options.percent,
                                              [=] (int v)
                                                {
                                                  state->percent = v;
                                                  configure (*state);
                                                }));
  gtk_box_append (
      settings,
      bauhaus::chooser (_ (resolution.label),
                        { { 512, "512" }, { 1024, "1024" }, { 2048, "2048" } },
                        options.quality.resolution,
                        [=] (int v)
                          {
                            state->quality.resolution = v;
                            configure (*state);
                          }));
  gtk_box_append (
      settings, bauhaus::chooser (_ ("curve smoothing"),
                                  { { 0, _ ("sharp") }, { 1, _ ("smooth") } },
                                  options.quality.smooth,
                                  [=] (int v)
                                    {
                                      state->quality.smooth = v;
                                      configure (*state);
                                    }));
}
}
