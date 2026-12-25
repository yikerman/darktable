/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/edit.h"
#include "core/contract.hpp"
#include "core/decoded_image.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
float
exposure_value (const exposure_settings &e, exposure_field field)
{
  switch (field)
    {
    case exposure_field::ev:
      return e.ev;
    case exposure_field::black:
      return e.black;
    case exposure_field::compensate_bias:
      return e.compensate_bias;
    case exposure_field::compensate_highlights:
      return e.compensate_highlights;
    case exposure_field::deflicker:
      return e.deflicker;
    case exposure_field::percentile:
      return e.percentile;
    case exposure_field::target:
      return e.target;
    }
  throw std::invalid_argument ("unknown exposure field");
}

exposure_settings
default_exposure (bool first, bool scene_raw, bool monochrome, float baseline)
{
  exposure_settings defaults;
  if (first && scene_raw)
    {
      defaults.ev = baseline + (monochrome ? 0.f : .7f);
      defaults.black = monochrome ? 0.f : -1.f / 4096;
      defaults.compensate_bias = true;
    }
  defaults.compensate_highlights = first;
  return defaults;
}

static float
_compensation (const exposure_settings &e, exposure_facts facts)
{
  return (e.compensate_highlights ? std::clamp (facts.highlight_bias, 0.f, 4.f)
                                  : 0.f)
         - (e.compensate_bias ? std::clamp (facts.camera_bias, -5.f, 5.f)
                              : 0.f);
}

std::optional<exposure_settings>
change_exposure (exposure_settings e, exposure_field field, float value,
                 exposure_facts facts)
{
  if (!std::isfinite (value))
    return {};
  switch (field)
    {
    case exposure_field::ev:
      e.ev = std::clamp (value, -18.f, 18.f);
      break;
    case exposure_field::black:
      e.black = std::clamp (value, -1.f, 1.f);
      break;
    case exposure_field::percentile:
      e.percentile = std::clamp (value, 0.f, 100.f);
      break;
    case exposure_field::target:
      e.target = std::clamp (value, -18.f, 18.f);
      break;
    case exposure_field::compensate_bias:
      e.compensate_bias = value != 0;
      break;
    case exposure_field::compensate_highlights:
      e.compensate_highlights = value != 0;
      break;
    case exposure_field::deflicker:
      if (value != 0 && !facts.raw_histogram)
        return {};
      e.deflicker = value != 0;
      break;
    }

  // keep the requested field. a hidden manual white point cannot constrain
  // automatic black, and a measured adjustment must never replace manual EV.
  if (!e.deflicker)
    {
      const float compensation = _compensation (e, facts);
      const float white = std::exp2 (-(e.ev + compensation));
      if (e.black >= white)
        {
          if (field == exposure_field::black)
            e.ev = -std::log2 (e.black + .01f) - compensation;
          else
            e.black = white - .01f;
        }
    }
  return e;
}

exposure_facts
camera_exposure (const input_facts &facts)
{
  return { facts.camera_bias, facts.highlight_bias };
}

exposure_facts
camera_exposure (const decoded_image &image)
{
  auto facts = camera_exposure (image.facts);
  facts.raw_histogram = image.integer_mosaic ();
  return facts;
}

exposure_transform
resolve_exposure (const exposure_settings &e, exposure_facts facts,
                  std::optional<float> measured_ev)
{
  pre (e.deflicker == measured_ev.has_value ());
  const float ev
      = e.deflicker ? *measured_ev : e.ev + _compensation (e, facts);
  const float white = std::exp2 (-ev);
  const float black = e.black >= white ? white - .01f : e.black;
  return { black, 1.f / (white - black) };
}
}
