/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/color_picker_proxy.hpp"
#include "runtime/frame_output.h"
#include "runtime/point.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dt
{
point_in<space::shown>
sample_box::position (pixel_point p, pixel_rect bounds) const
{
  return { bounds.x + p.x * bounds.width - .5,
           bounds.y + p.y * bounds.height - .5 };
}

std::optional<pixel_rect>
sample_box::region (const transform<space::input, space::shown> &map,
                    rect_in<space::input> input) const
{
  std::array<double, 4> x, y;
  unsigned i = 0;
  for (double u : { start.x, end.x })
    for (double v : { start.y, end.y })
      {
        const auto p = map.reverse (position ({ u, v }, map.bounds));
        x[i] = p.x + .5 - input.x;
        y[i] = p.y + .5 - input.y;
        ++i;
      }
  // average the opposing corners after backprojection (color_picker.c:424-465)
  const auto span = [] (std::array<double, 4> &a, int extent)
    {
      std::ranges::sort (a);
      const auto first = std::floor ((a[0] + a[1]) * .5);
      const auto last = std::max (first + 1, std::floor ((a[2] + a[3]) * .5));
      const auto edge = [extent] (double value)
        { return int (std::clamp (value, 0., double (extent))); };
      return std::pair{ edge (first), edge (last) };
    };
  const auto [left, right] = span (x, input.width);
  const auto [top, bottom] = span (y, input.height);
  if (left >= right || top >= bottom)
    return {};
  return pixel_rect{ input.x + left, input.y + top, right - left,
                     bottom - top };
}

namespace
{
pixel_point
_clipped (pixel_point p)
{
  return { std::clamp (p.x, 0., 1.), std::clamp (p.y, 0., 1.) };
}

sample_box
_padded (pixel_point a, pixel_point b, pixel_point delta)
{
  return { _clipped ({ std::min (a.x, b.x) - delta.x,
                       std::min (a.y, b.y) - delta.y }),
           _clipped ({ std::max (a.x, b.x) + delta.x,
                       std::max (a.y, b.y) + delta.y }) };
}
}

sample_box
sample_box::point (pixel_point p)
{
  p = _clipped (p);
  return { p, p };
}

sample_drag::sample_drag (const sample_box *previous, pixel_point press,
                          pixel_point size, double margin)
    : press (press), anchor (_clipped (press)),
      padding{ margin / size.x, margin / size.y }, initial{ press, press }
{
  // native row and column picks have no distinct corners to resize
  if (previous && previous->has_corners ())
    {
      const auto [a, b] = *previous;
      const auto x0 = std::abs (press.x - a.x), x1 = std::abs (press.x - b.x);
      const auto y0 = std::abs (press.y - a.y), y1 = std::abs (press.y - b.y);
      if (std::min (x0, x1) * size.x < 6 && std::min (y0, y1) * size.y < 6)
        {
          anchor = { x0 < x1 ? b.x : a.x, y0 < y1 ? b.y : a.y };
          if (margin > 0)
            initial = *previous;
          return;
        }
    }
  // preview clicks pick a square. native edits use a single pixel
  if (margin > 0)
    initial = _padded (press, press, { .02, .02 * size.x / size.y });
}

sample_box
sample_drag::box (pixel_point point) const
{
  return point == press ? initial : _padded (anchor, point, padding);
}

std::optional<exposure_suggestion>
exposure_suggestion::from (const render_view &view, std::size_t index,
                           exposure_facts facts)
{
  const auto result = view.accepted ();
  if (!result || !view.current (result->id)
      || index >= result->frame->observations.size ())
    return {};
  const auto &sample = result->frame->observations[index];
  const auto *pick = std::get_if<picker_values> (&sample.values);
  if (!pick || !sample.request.through
      || sample.request.space != measurement_space::working)
    return {};
  const auto &root = *result->request->closure.root;
  const auto item
      = std::ranges::find (root.stack, *sample.request.through, &instance::id);
  if (item == root.stack.end () || !item->enabled || item->coverage
      || item->opacity != 1 || item->mode != DEVELOP_BLEND_NORMAL2)
    return {};
  const auto params = item->params.find<exposure_settings> ();
  if (!params || params->deflicker)
    return {};
  const auto &m = working_profile (root.working).to_xyz;
  const auto &v = pick->mean;
  const auto y = m[1] * v[0] + m[4] * v[1] + m[7] * v[2];
  const auto transform = resolve_exposure (*params, facts);
  if (!(y > 0))
    return {};
  // invert the same black-offset exposure that produced the observed patch
  const float white = transform.black + 1.f / transform.scale;
  const float next = transform.black + y / (.1845f * transform.scale);
  if (!(next > 0 && std::isfinite (next)))
    return {};
  return exposure_suggestion (
      result, item->id,
      std::clamp (params->ev - std::log2 (next / white), -18.f, 18.f));
}

bool
exposure_suggestion::accept (const render_view &view, bound_image &image)
{
  const auto result = std::exchange (frame, {}).lock ();
  if (!result || result != view.accepted () || !view.current (result->id)
      || result->request->closure.root != image.document.editor.current ())
    return false;
  return image.actions.send (
             result->id.session,
             set_exposure{ instance, exposure_field::ev, value })
         == action_result::changed;
}
}
