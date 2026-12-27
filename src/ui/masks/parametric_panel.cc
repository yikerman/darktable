/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/frame_output.h"
#include "ui/masks/editor.hpp"

#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
// channel ramps follow the same colors as the mask overlay
// (blend_gui.c:194-314)
static std::vector<bauhaus::stop>
_ramp (mask_channel component)
{
  using enum mask_channel;
  switch (component)
    {
    case gray:
    case lightness:
    case jz:
    case lab_l:
      return { { 0, { 0, 0, 0, 1 } }, { 1, { .75f, .75f, .75f, 1 } } };
    case red:
      return { { 0, { 0, 0, 0, 1 } }, { 1, { .75f, 0, 0, 1 } } };
    case green:
      return { { 0, { 0, 0, 0, 1 } }, { 1, { 0, .75f, 0, 1 } } };
    case blue:
      return { { 0, { 0, 0, 0, 1 } }, { 1, { 0, 0, .75f, 1 } } };
    case chroma:
    case cz:
    case saturation:
      return { { 0, { .5f, .5f, .5f, 1 } }, { 1, { .5f, 0, .5f, 1 } } };
    case lab_a:
      return {
        { 0.000f, { 0.0112790f, 0.7500000f, 0.5609999f, 1.0f } },
        { 0.250f, { 0.2888855f, 0.7500000f, 0.6318934f, 1.0f } },
        { 0.375f, { 0.4872486f, 0.7500000f, 0.6825501f, 1.0f } },
        { 0.500f, { 0.7500000f, 0.7499399f, 0.7496052f, 1.0f } },
        { 0.625f, { 0.7500000f, 0.5054633f, 0.5676756f, 1.0f } },
        { 0.750f, { 0.7500000f, 0.3423850f, 0.4463195f, 1.0f } },
        { 1.000f, { 0.7500000f, 0.1399815f, 0.2956989f, 1.0f } },
      };
    case lab_b:
      return {
        { 0.000f, { 0.0162050f, 0.1968228f, 0.7500000f, 1.0f } },
        { 0.250f, { 0.2027354f, 0.3168822f, 0.7500000f, 1.0f } },
        { 0.375f, { 0.3645722f, 0.4210476f, 0.7500000f, 1.0f } },
        { 0.500f, { 0.6167146f, 0.5833379f, 0.7500000f, 1.0f } },
        { 0.625f, { 0.7500000f, 0.6172369f, 0.5412091f, 1.0f } },
        { 0.750f, { 0.7500000f, 0.5590797f, 0.3071980f, 1.0f } },
        { 1.000f, { 0.7500000f, 0.4963975f, 0.0549797f, 1.0f } },
      };
    case hue:
      return {
        { 0.000f, { 0.7500000f, 0.2500000f, 0.2500000f, 1.0f } },
        { 0.167f, { 0.7500000f, 0.7500000f, 0.2500000f, 1.0f } },
        { 0.333f, { 0.2500000f, 0.7500000f, 0.2500000f, 1.0f } },
        { 0.500f, { 0.2500000f, 0.7500000f, 0.7500000f, 1.0f } },
        { 0.667f, { 0.2500000f, 0.2500000f, 0.7500000f, 1.0f } },
        { 0.833f, { 0.7500000f, 0.2500000f, 0.7500000f, 1.0f } },
        { 1.000f, { 0.7500000f, 0.2500000f, 0.2500000f, 1.0f } },
      };
    case hz:
      return {
        { 0.000f, { 0.7500000f, 0.1946971f, 0.3697612f, 1.0f } },
        { 0.082f, { 0.7500000f, 0.2278141f, 0.2291548f, 1.0f } },
        { 0.150f, { 0.7500000f, 0.3132381f, 0.1653960f, 1.0f } },
        { 0.275f, { 0.7483232f, 0.7500000f, 0.1939316f, 1.0f } },
        { 0.378f, { 0.2642865f, 0.7500000f, 0.2642768f, 1.0f } },
        { 0.570f, { 0.0233180f, 0.7493543f, 0.7500000f, 1.0f } },
        { 0.650f, { 0.1119025f, 0.5116763f, 0.7500000f, 1.0f } },
        { 0.762f, { 0.3331225f, 0.3337235f, 0.7500000f, 1.0f } },
        { 0.883f, { 0.7464700f, 0.2754816f, 0.7500000f, 1.0f } },
        { 1.000f, { 0.7500000f, 0.1946971f, 0.3697612f, 1.0f } },
      };
    case lab_hue:
      return {
        { 0.000f, { 0.7500000f, 0.2200405f, 0.4480174f, 1.0f } },
        { 0.104f, { 0.7500000f, 0.2475123f, 0.2488547f, 1.0f } },
        { 0.200f, { 0.7500000f, 0.3921083f, 0.2017670f, 1.0f } },
        { 0.295f, { 0.7500000f, 0.7440329f, 0.3011876f, 1.0f } },
        { 0.377f, { 0.3813996f, 0.7500000f, 0.3799668f, 1.0f } },
        { 0.503f, { 0.0747526f, 0.7500000f, 0.7489037f, 1.0f } },
        { 0.650f, { 0.0282981f, 0.3736209f, 0.7500000f, 1.0f } },
        { 0.803f, { 0.2583821f, 0.2591069f, 0.7500000f, 1.0f } },
        { 0.928f, { 0.7500000f, 0.2788102f, 0.7492077f, 1.0f } },
        { 1.000f, { 0.7500000f, 0.2200405f, 0.4480174f, 1.0f } },
      };
    }
  std::unreachable ();
}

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
  const auto [low, span] = mask_scale (p.component, p.boost);
  const bool both = p.show_output ();
  auto *section = gtk_expander_new (_ ("controls"));
  auto *title = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
  auto *toggle = button (
      title, both ? "view-dual-symbolic" : "go-next-symbolic",
      _ ("show output range"),
      [this, at, both]
        {
          if (both && armed && armed->source.from == guide::candidate)
            use (tool::pan);
          change (
              [=] (tree &t)
                {
                  std::get<parametric> (t.write (at.id).value).view
                      = both ? range_view::input : range_view::both;
                });
        });
  gtk_widget_set_name (toggle, "mask-output-toggle");
  gtk_box_append (title, gtk_label_new (_ ("controls")));
  gtk_expander_set_label_widget (GTK_EXPANDER (section), GTK_WIDGET (title));
  auto *fields = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1));
  gtk_expander_set_child (GTK_EXPANDER (section), GTK_WIDGET (fields));
  gtk_expander_set_expanded (GTK_EXPANDER (section), true);
  gtk_box_append (box, section);
  for (const auto side : { guide::input, guide::candidate })
    {
      if (side == guide::candidate && !both)
        continue;
      const auto band = p.bands[std::size_t (side)];
      auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
      gtk_box_append (fields, GTK_WIDGET (bar));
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
                  if (armed)
                    use (tool::pan);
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
          _ramp (p.component));
      auto *rail = bauhaus::track (track);
      gtk_widget_add_css_class (rail, "mask-range");
      if (at.parent
          && std::get<mask_group> (
                 editor.current ()->masks.at (*at.parent).value)
                 .members.at (at.index)
                 .invert)
        gtk_widget_add_css_class (rail, "mask-reversed");
      gtk_widget_set_size_request (rail, 32, 28);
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
  if (p.adjustable ())
    {
      slider (fields, _ ("boost factor"), { 0, 18, 0, 0, 3, 0, 3, _ (" EV") },
              p.boost,
              [this, at] (double ev)
                {
                  change (
                      [=] (tree &t)
                        {
                          std::get<parametric> (t.write (at.id).value)
                              .set_boost (float (ev));
                        });
                });
      gtk_widget_set_name (gtk_widget_get_last_child (GTK_WIDGET (fields)),
                           "mask-boost");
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
       selection = *armed, id = view.id,
       boost = p->boost] (std::stop_token stop)
        {
          const auto plane = values ? *values
                                    : engine->render (request, *original, stop)
                                          .channel.value ();
          return range_result{ id, selection,
                               pick_band (plane, selection.source.component,
                                          region, boost) };
        },
      done.remote ());
}
}
