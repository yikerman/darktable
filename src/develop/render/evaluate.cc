/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/evaluate.h"
#include "develop/render/coverage.h"
#include "develop/render/point.h"

#include <stdexcept>

namespace dt
{
static image_buffer _convert(const image_buffer &input, color_conversion conversion,
                             dt_colorspaces_color_profile_type_t working)
{
  switch(conversion)
  {
    case color_conversion::none: return input;
    case color_conversion::rgb_to_lab: return rgb_to_lab(input, working);
    case color_conversion::lab_to_rgb: return lab_to_rgb(input, working);
  }
  throw std::invalid_argument("unknown conversion");
}

static image_buffer _apply(const image_buffer &input, const prepared_step &step, const settings &params)
{
  if(step.transform) return apply_exposure(input, *step.transform);
  if(auto *contrast = std::get_if<color_contrast>(&params)) return apply_color_contrast(input, *contrast);
  throw std::invalid_argument("operation unavailable for this input");
}

evaluated_image evaluate_cpu(const prepared_render &plan, const render_input &input)
{
  const auto &request = *plan.request;
  const auto &options = request.options;
  if(input.source != request.closure.root->source || input.pixels.grid() != options.grid)
    throw std::invalid_argument("input does not match render request");
  if(plan.stages.size() != 1 || !options.measurements.empty())
    throw std::invalid_argument("additional render inputs required");

  const auto &stage = plan.stages.back();
  const edit &image = *stage.image;
  auto current = input.pixels.crop(options.region);
  coverage_planes planes;
  for(const auto &step : stage.steps)
  {
    if(current.format() != step.input) throw std::invalid_argument("wrong input sample format");
    const instance &item = image.stack[step.index];
    std::optional<image_buffer> candidate;
    if(step.candidate)
    {
      const auto in = _convert(current, step.enter, image.working);
      candidate = _convert(_apply(in, step, item.params), step.leave, image.working);
    }

    for(const auto id : step.produce)
      planes.emplace(id, make_coverage(image.masks.at(id), current, candidate ? &*candidate : nullptr, planes));
    if(step.apply)
      current = !item.coverage && item.opacity == 1 && item.mode == DEVELOP_BLEND_NORMAL2
                  ? *candidate : blend_scene(current, *candidate, item, planes);
    for(const auto id : step.release) planes.erase(id);
  }

  const auto plane = options.plane ? planes.at(*options.plane) : std::nullopt;
  if(options.format.role == channel_role::coverage)
  {
    if(!plane) throw std::invalid_argument("requested coverage is inactive");
    return {*plane, plane};
  }
  if(current.format().model != color_model::rgb)
    throw std::invalid_argument("expected working RGB");
  return {current, plane};
}
}
