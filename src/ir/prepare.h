/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "ir/backend.h"
#include "ir/request.h"
#include <stop_token>

namespace dt
{
struct raw_histogram;
struct camera_profile;

struct prepared_step
{
  std::size_t index; // in the immutable edit's stack
  bool apply, candidate;
  bound_operation op;
  operation_frame frame; // of the complete input
  // to the complete output. the frame stays if the step does not apply
  frame_change change;
  sensor_levels saturation; // of the input
  sample_format input, output;
  std::optional<std::size_t> layer{}; // index into prepared_render::stages
  std::vector<mask_id> produce{},
      release{}; // children first, release after blending
  std::vector<std::size_t> measurements{}; // indices in render_options

  bool publish_mask = false;
  bool suppress_mask = false;
  std::optional<grid_map>
      raster_grid{}; // committed on the producer's native frame
  reading_domain reading = reading_domain::none;
  bool
  measures_input () const
  {
    return reading == reading_domain::complete_input
           || reading == reading_domain::focused_input;
  }

  // masks and the detail plane follow the photograph into another frame
  bool
  moves () const
  {
    return apply && op.spec->geometry;
  }

  // its output takes the place of the picture and is never blended
  bool
  replaces () const
  {
    return apply
           && (!op.spec->preserves_frame ()
               || op.spec->reads != op.spec->gives);
  }

  // whether one sample needs all of the input, so that no part of the frame
  // is cheaper than the frame
  bool needs_everything () const;
};

// the complete input of a step before rgb, if a window of it cannot be
// computed from a window of the original
struct retained_input
{
  std::size_t step; // in prepared_stage::steps
  image_buffer pixels;
  std::map<mask_id, std::optional<image_buffer>> planes{};
  std::map<instance_id, image_buffer> masks{};
};

struct prepared_resize
{
  std::size_t before; // in prepared_stage::steps
  grid_map map;
};

struct prepared_stage
{
  revision_stage key;
  valid_edit image;
  operation_frame frame; // of the complete result
  bool detail = false;   // whether the sensor's detail plane is needed
  std::vector<prepared_step> steps{};
  std::optional<std::size_t>
      last_reader{}; // stage consuming the nested result
  std::optional<retained_input> retained{};
  std::shared_ptr<const raw_histogram> histogram{};
  std::shared_ptr<const camera_profile> camera{}; // of a sensor with one
  sensor_levels sensor_gains{ 1, 1, 1, 1 }; // before changes to RGB exposure
  std::optional<std::size_t> output{};      // first step in output colors
  operation_readings readings{};       // of the retained sensor prefix
  std::optional<prepared_resize> resize{};
};

struct prepared_render
{
  request_ptr request;
  std::vector<prepared_stage> stages{}; // in closure order, root last
  std::optional<typed_settings> view{}; // of render_options::view
  backend device = backend::cpu;
  std::stop_token stop{};
  // for input analysis, the final operation is a consumer of the prefix
  std::optional<prepared_step> probe{};
};

// index in the authored stack. disabled ordinary steps do not end the suffix
std::size_t output_start (const edit &image, const render_options &options);
std::size_t resize_start (const edit &image, const render_options &options);

grid_map grid_after (const grid_map &input, const frame_change &native,
                     const frame_change &sampled);

bool monochrome_sensor (const valid_edit &image);
sensor_readout read_sensor (const valid_edit &image, const input_facts &facts);
sensor_levels camera_levels (const valid_edit &image,
                             operation_frame original);

// takes the frame of the original of an edit. its facts must live as long as
// the result
prepared_render
prepare_render (request_ptr request,
                const std::function<operation_frame (const edit &)> &original,
                bool before = false);
}
