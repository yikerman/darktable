/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/backend.h"
#include "ir/request.h"
#include <stop_token>

namespace dt
{
enum class analysis_domain
{
  none,
  full_raw
};
enum class color_conversion
{
  none,
  rgb_to_lab,
  lab_to_rgb
};

struct prepared_step
{
  std::size_t index; // in the immutable edit's stack
  bool apply, candidate;
  sample_format input, operation, output;
  color_conversion enter = color_conversion::none,
                   leave = color_conversion::none;
  std::optional<bound_operation> bound{}; // of a registered operation
  std::optional<exposure_transform> transform{};
  analysis_domain analysis = analysis_domain::none;
  std::optional<white_balance> followed_balance{};
  std::optional<std::size_t> secondary{}; // index into prepared_render::stages

  // null selects the complete input where local bounds are not known
  std::optional<pixel_rect> input_window{};
  std::vector<mask_id> produce{},
      release{}; // children first, release after blending
  bool guide_input = false, guide_candidate = false;
  std::vector<std::size_t> measurements{}; // indices in render_options
};

struct prepared_mosaic
{
  image_buffer pixels;
  white_balance balance;
  demosaic method;
  std::size_t step;
};

struct prepared_stage
{
  revision_stage key;
  std::shared_ptr<const edit> image;
  std::vector<prepared_step> steps{};
  std::optional<std::size_t>
      last_reader{}; // stage consuming the nested result
  std::optional<prepared_mosaic> sensor{};
};

struct prepared_render
{
  request_ptr request;
  std::vector<prepared_stage> stages{}; // in closure order, root last
  std::optional<typed_settings> view{}; // of render_options::view
  backend device = backend::cpu;
  std::stop_token stop{};
};

prepared_render prepare_render (request_ptr request);
}
