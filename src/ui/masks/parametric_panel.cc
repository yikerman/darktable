/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/frame_output.h"
#include "ui/masks/editor.hpp"

#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
void
mask_editor::range (row at, guide side, mask_band band)
{
  change (
      [=] (tree &t)
        {
          std::get<parametric> (t.write (at.id).value)
              .bands[std::size_t (side)] = band;
        });
}

void
mask_editor::parametric_panel (GtkBox *box, row at, const parametric &p)
{
  const bool lab = p.component == mask_channel::lab_a
                   || p.component == mask_channel::lab_b;
  const bool jz
      = p.component == mask_channel::jz || p.component == mask_channel::cz;
  const float low = lab ? -.5f : 0.f, span = jz ? .01f : 1.f;
  for (const auto side : { guide::input, guide::candidate })
    {
      const auto band = p.bands[std::size_t (side)];
      auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
      gtk_box_append (box, GTK_WIDGET (bar));
      const channel_view source{ *target, side, p.component };
      const pick_target destination{ at, source };
      std::vector<double> displayed;
      for (const auto v : band.limits)
        displayed.push_back (std::clamp (double ((v - low) / span), 0., 1.));
      if (!band.enabled && band.limits == mask_band{}.limits)
        displayed = { 0, 0, 1, 1 };
      auto *track = bauhaus::range (
          side == guide::input ? _ ("input") : _ ("output"),
          { 0, 1, .001, 0, 3 }, { 0, 0, 1, 1 }, displayed,
          [this, at, band, side, low, span, life = std::weak_ptr (binding)] (
              drag_phase phase, const std::vector<double> &values)
            {
              if (life.expired ())
                return;
              if (phase == drag_phase::begin)
                {
                  begin ();
                  return;
                }
              if (!token)
                return;
              if (phase != drag_phase::cancel)
                {
                  auto next = band;
                  for (std::size_t i = 0; i < 4; ++i)
                    next.limits[i] = low + span * values[i];
                  next.enabled = values[1] > 0 || values[2] < 1;
                  if (!values[1])
                    next.limits[0] = next.limits[1]
                        = std::numeric_limits<float>::lowest ();
                  if (values[2] == 1)
                    next.limits[2] = next.limits[3]
                        = std::numeric_limits<float>::max ();
                  range (at, side, next);
                }
              if (phase == drag_phase::end || phase == drag_phase::cancel)
                end (phase == drag_phase::cancel);
            },
          { { 0, { 0, 0, 0, 1 } }, { 1, { .75, .75, .75, 1 } } });
      gtk_widget_set_hexpand (track, true);
      gtk_box_append (bar, track);
      auto *picker = bauhaus::add_picker (track, _ ("pick range"));
      gtk_widget_set_name (picker, side == guide::input ? "mask-pick-input"
                                                        : "mask-pick-output");
      if (armed == destination)
        gtk_widget_set_state_flags (picker, GTK_STATE_FLAG_CHECKED, false);
      controls.push_back (gtk::connect (picker, "clicked",
                                        [this, destination]
                                          {
                                            if (armed == destination)
                                              use (tool::pan);
                                            else
                                              {
                                                armed = destination;
                                                channel = destination.source;
                                                use (tool::pick);
                                              }
                                          }));
      button (bar, "view-reveal-symbolic", _ ("display channel"),
              [this, source]
                {
                  channel = channel == source ? std::nullopt
                                              : std::optional (source);
                  take_canvas ();
                  update ();
                });
      button (bar, "object-flip-vertical-symbolic", _ ("invert range"),
              [this, at, side, band]
                {
                  auto next = band;
                  next.invert = !next.invert;
                  range (at, side, next);
                });
      button (bar,
              band.enabled ? "media-playback-pause-symbolic"
                           : "media-playback-start-symbolic",
              _ ("enable range"),
              [this, at, side, band]
                {
                  auto next = band;
                  next.enabled = !next.enabled;
                  range (at, side, next);
                });
    }
}

void
mask_editor::pick (pixel_point end, const canvas_frame &frame)
{
  const auto &view = *frame.image;
  if (!armed || focus != armed->at || target != armed->source.id
      || !primary->current (view.id)
      || view.request->closure.root != editor.current ())
    return;
  const auto &form = editor.current ()->masks.at (armed->at.id);
  const auto *p = std::get_if<parametric> (&form.value);
  if (!p || p->component != armed->source.component)
    return;
  const auto a = frame.map.reverse (*start), b = frame.map.reverse (end);
  const auto bounds = frame.map.bounds;
  const auto clip = [] (double v, int from, int count)
    { return std::clamp (int (std::floor (v + .5)), from, from + count - 1); };
  const int left = clip (std::min (a.x, b.x), bounds.x, bounds.width),
            right = clip (std::max (a.x, b.x), bounds.x, bounds.width);
  const int top = clip (std::min (a.y, b.y), bounds.y, bounds.height),
            bottom = clip (std::max (a.y, b.y), bounds.y, bounds.height);
  const pixel_rect region{ left, top, right - left + 1, bottom - top + 1 };
  if (picked)
    picked->cancel ();
  // an overlay can switch channels without disarming the row's picker
  auto values = view.frame->channel;
  request_ptr request;
  if (view.request->options.channel != armed->source)
    {
      values.reset ();
      auto options = view.request->options;
      options.channel = armed->source;
      options.region = region;
      options.measurements.clear ();
      options.show_mask = false;
      options.plane.reset ();
      request = capture_request (editor.current (), image->document.resources,
                                 options);
    }
  picked = workers.submit (
      [values, request, engine = engine, original = frame.original, region,
       selection = *armed, id = view.id] (std::stop_token stop)
        {
          const auto plane = values ? *values
                                    : engine->render (request, *original, stop)
                                          .channel.value ();
          return range_result{ id, selection,
                               pick_band (plane, selection.source.component,
                                          region) };
        },
      done.remote ());
}
}
