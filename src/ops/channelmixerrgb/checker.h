/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/channelmixerrgb/prepare.h"
#include "ops/exposure/edit.h"
#include "runtime/operation.h"

#include <expected>

namespace dt::ops::calibration
{
struct patch
{
  cmsCIELab reference;
  xy center;
};

struct target
{
  float aspect, radius;
  int gray, white;
  std::span<const patch> patches;
};

const target &chart (int index);

struct checker_request
{
  std::array<float, 8> corners{ .1f, .1f, .9f, .1f, .9f, .9f, .1f, .9f };
  float scale = .5f;
  int chart = 0, strategy = 0;
  bool validate = false;
  bool operator== (const checker_request &) const = default;
};

struct checker_reading
{
  checker_request request;
  std::vector<std::array<float, 4>> sums;
  dt_colorspaces_color_profile_type_t working;
  memory_budget::claim held{};
  std::optional<cmsMAT3> input_from_xyz{};
};

struct checker_levels
{
  double black, white;
};

struct checker_error
{
  double mean = 0, maximum = 0;
};

enum class normalization_error
{
  upstream,
  fit
};

struct checker_result
{
  std::optional<channelmixerrgb_settings> profile;
  std::vector<float> errors;
  checker_error input{}, balanced{}, output{};
  std::optional<checker_levels> levels{};

  std::expected<exposure_settings, normalization_error>
  exposure (const edit &image, instance_id id, exposure_facts facts) const;
};

bool convex (const std::array<float, 8> &q);
cmsMAT3 projection (const std::array<float, 8> &corners);
xy project (const cmsMAT3 &model, xy point);
checker_reading read_checker (device_chain &chain, const image_buffer &pixels,
                              const channelmixerrgb_settings &p,
                              const operation_context &context,
                              const checker_request &request);
input_analysis checker_analysis (checker_request request);
checker_result solve_checker (const checker_reading &reading,
                              const channelmixerrgb_settings &p);
xy match_light (const transform &t, cmsVEC3 input, cmsVEC3 goal, bool mix);
cmsVEC3 balanced (const transform &t, cmsVEC3 xyz, bool mix);
}
