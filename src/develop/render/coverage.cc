/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/coverage.h"

#include "dt_hl_blend_fill_cpu.h"
#include "dt_hl_blend_opacity_cpu.h"
#include "dt_hl_blend_scene_cpu.h"
#include "dt_hl_blend_threshold_cpu.h"
#include "dt_hl_mask_combine_cpu.h"

#include <stdexcept>
#include <utility>

namespace dt
{
static constexpr sample_format _coverage{color_model::none, channel_role::coverage};

static void _check_grid(const image_buffer &input, const image_buffer &other)
{
  if(input.bounds() != other.bounds() || input.grid() != other.grid())
    throw std::invalid_argument("incompatible blend inputs");
}

static void _check_plane(const image_buffer &input, const image_buffer &plane)
{
  _check_grid(input, plane);
  if(plane.format() != _coverage) throw std::invalid_argument("expected a coverage plane");
}

static image_buffer _plane(const image_buffer &input)
{
  return image_buffer::allocate(input.bounds(), _coverage, input.grid());
}

static image_buffer _fill(const image_buffer &input, float value)
{
  auto result = _plane(input);
  if(dt_hl_blend_fill_cpu(value, result.raw())) throw std::runtime_error("coverage fill failed");
  return result;
}

static image_buffer _opacity(const image_buffer &plane, float opacity, bool invert)
{
  if(!invert && opacity == 1.f) return plane;
  auto result = _plane(plane);
  if(dt_hl_blend_opacity_cpu(plane.raw(), opacity, invert, result.raw()))
    throw std::runtime_error("coverage opacity failed");
  return result;
}

static const std::optional<image_buffer> &_lookup(const image_buffer &input,
                                                  const coverage_planes &planes, mask_id id)
{
  const auto it = planes.find(id);
  if(it == planes.end()) throw std::invalid_argument("missing coverage plane");
  if(it->second) _check_plane(input, *it->second);
  return it->second;
}

std::optional<image_buffer> make_coverage(const mask &part, const image_buffer &input,
                                          const image_buffer *candidate, const coverage_planes &planes,
                                          const image_buffer *raster)
{
  std::optional<image_buffer> plane;
  if(const auto *value = std::get_if<float>(&part.value)) plane = _fill(input, *value);
  else if(const auto *t = std::get_if<threshold>(&part.value))
  {
    const auto *source = t->from == guide::candidate ? candidate : &input;
    if(!source || source->format().model != color_model::rgb)
      throw std::invalid_argument("threshold requires an RGB guide");
    _check_grid(input, *source);
    plane = _plane(input);
    if(dt_hl_blend_threshold_cpu(source->raw(), static_cast<int>(t->component), t->minimum, plane->raw()))
      throw std::runtime_error("mask threshold failed");
  }
  else if(const auto *group = std::get_if<mask_group>(&part.value))
  {
    for(const auto &member : *group)
    {
      const auto &child = _lookup(input, planes, member.child);
      if(!child) continue;
      if(!plane || member.combine == DT_MASKS_COMBINE_REPLACE) plane = child;
      else
      {
        auto next = _plane(input);
        if(dt_hl_mask_combine_cpu(plane->raw(), child->raw(), member.combine, 1.f, 0, next.raw()))
          throw std::runtime_error("mask combination failed");
        plane = std::move(next);
      }
    }
  }
  else
  {
    if(!raster) throw std::invalid_argument("missing raster mask");
    _check_plane(input, *raster);
    plane = *raster;
  }
  if(!plane) return {};
  return _opacity(*plane, part.opacity, part.invert);
}

image_buffer blend_scene(const image_buffer &input, const image_buffer &candidate, const instance &item,
                         const coverage_planes &planes)
{
  if(!item.enabled) return input;
  if(input.format().model != color_model::rgb || candidate.format() != input.format())
    throw std::invalid_argument("scene blend requires matching RGB images");
  _check_grid(input, candidate);

  // reject a display or Lab blend before the scene kernel's default (normal) branch
  switch(item.mode & ~DEVELOP_BLEND_REVERSE)
  {
    case DEVELOP_BLEND_NORMAL2:
    case DEVELOP_BLEND_MULTIPLY:
    case DEVELOP_BLEND_AVERAGE:
    case DEVELOP_BLEND_ADD:
    case DEVELOP_BLEND_SUBTRACT:
    case DEVELOP_BLEND_SUBTRACT_INVERSE:
    case DEVELOP_BLEND_DIFFERENCE:
    case DEVELOP_BLEND_DIFFERENCE2:
    case DEVELOP_BLEND_DIVIDE:
    case DEVELOP_BLEND_DIVIDE_INVERSE:
    case DEVELOP_BLEND_LIGHTNESS:
    case DEVELOP_BLEND_CHROMATICITY:
    case DEVELOP_BLEND_RGB_R:
    case DEVELOP_BLEND_RGB_G:
    case DEVELOP_BLEND_RGB_B:
    case DEVELOP_BLEND_GEOMETRIC_MEAN:
    case DEVELOP_BLEND_HARMONIC_MEAN: break;
    default: throw std::invalid_argument("unsupported scene blend mode");
  }
  const auto plane = item.coverage ? _lookup(input, planes, *item.coverage) : std::nullopt;
  const auto coverage = plane ? _opacity(*plane, item.opacity, false) : _fill(input, item.opacity);
  auto result = image_buffer::allocate(input.bounds(), input.format(), input.grid());
  if(dt_hl_blend_scene_cpu(input.raw(), candidate.raw(), coverage.raw(), item.mode, 1.f, 1, result.raw()))
    throw std::runtime_error("scene blend failed");
  return result;
}
}
