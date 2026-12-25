/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/evaluate.h"

namespace dt
{
edit initial_edit (const decoded_image &image);
pixel_rect photo_bounds (const edit &image, const decoded_image &original,
                         const render_options &options = {});
exposure_facts camera_exposure (const decoded_image &image);
// the picture before the first geometry step of the stack
pixel_rect photo_frame (const input_facts &facts);
pixel_rect photo_frame (const decoded_image &original);

// between the full input of one instance and the picture that options show.
// only geometry downstream of the instance moves a point
struct edit_projection
{
  pixel_rect bounds;
  struct change
  {
    operation_values op;
    pixel_rect input;
  };
  std::vector<change> downstream;
  std::optional<grid_map> sampling;

  edit_projection (const edit &image, instance_id instance, pixel_rect frame,
                   const render_options &options = {});
  pixel_point forward (pixel_point input) const;
  pixel_point reverse (pixel_point shown) const;
  // fractions of the bounds
  pixel_point forward (mask_point input) const;
  mask_point normalize (pixel_point shown) const;
};

struct prepared_photo
{
  using binding = std::pair<source_id, dt_colorspaces_color_profile_type_t>;
  prepared_render plan;
  std::map<binding, decoded_image> inputs;

  const decoded_image &source (const prepared_stage &stage) const;
};

// resolve nested originals and full-domain analysis once, before selecting
// windows
prepared_photo prepare_photo (request_ptr request,
                              const decoded_image &original,
                              const decode_admission &admit = {},
                              const decode_admission &analysis = {},
                              std::stop_token stop = {});
render_input prepare_input (const prepared_stage &stage,
                            const decoded_image &input, bool detail,
                            std::optional<pixel_rect> window = {},
                            sensor_execution execution = {});
evaluated_image evaluate_photo (const prepared_photo &photo,
                                std::size_t retained_limit);
evaluated_image
evaluate_photo (request_ptr request, const decoded_image &original,
                std::size_t retained_limit = 512u * 1024 * 1024);
}
