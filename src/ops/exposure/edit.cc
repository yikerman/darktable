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

float
exposure_compensation (const exposure_settings &e, exposure_facts facts)
{
  return (e.compensate_highlights ? facts.highlight_bias : 0.f)
         - (e.compensate_bias ? facts.camera_bias : 0.f);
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
      if (value != 0 && !facts.automatic)
        return {};
      e.deflicker = value != 0;
      break;
    }

  // the inactive white point must not constrain a deflicker edit
  if (e.deflicker)
    return e;
  const float bias
      = e.gain_after_black ? 0.f : exposure_compensation (e, facts);
  if (const float white = std::exp2 (-(e.ev + bias)); e.black >= white)
    {
      if (field == exposure_field::black)
        e.ev = -std::log2 (e.black + .01f) - bias;
      else
        e.black = white - .01f;
    }
  return e;
}

exposure_facts
camera_exposure (const input_facts &facts)
{
  // files record nonsense at times (iop/exposure.c)
  return { std::clamp (facts.camera_bias, -5.f, 5.f),
           std::clamp (facts.highlight_bias, 0.f, 4.f), facts.raw (),
           facts.mosaic () && !facts.floating_raw };
}

exposure_transform
resolve_exposure (const exposure_settings &e, exposure_facts facts,
                  std::optional<float> measured_ev)
{
  pre (e.deflicker == measured_ev.has_value ());
  const auto bias = exposure_compensation (e, facts);
  if (e.gain_after_black)
    {
      if (measured_ev)
        return { e.black, std::exp2 (*measured_ev) };
      return { e.black, std::exp2 (bias) / (std::exp2 (-e.ev) - e.black) };
    }
  // a preset may have come from a camera with a different compensation
  const float white = std::exp2 (-measured_ev.value_or (e.ev + bias));
  const float black = e.black >= white ? white - .01f : e.black;
  return { black, 1.f / (white - black) };
}
}
