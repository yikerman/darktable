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
std::optional<exposure_suggestion>
exposure_suggestion::from (const render_view &view, std::size_t index)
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
  const auto *params = std::get_if<exposure> (&item->params);
  if (!params || params->deflicker)
    return {};
  const auto &m = working_profile (root.working).to_xyz;
  const auto &v = pick->mean;
  const auto y = m[1] * v[0] + m[4] * v[1] + m[7] * v[2];
  const auto &facts = result->request->options.exposure;
  const auto transform = resolve_exposure (
      *params, facts.contains (root.source) ? facts.at (root.source)
                                            : exposure_facts{});
  if (!transform || !(y > 0))
    return {};
  // invert the same black-offset exposure that produced the observed patch
  const float white = transform->black + 1.f / transform->scale;
  const float next = transform->black + y / (.1845f * transform->scale);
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
