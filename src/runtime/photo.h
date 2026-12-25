/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/evaluate.h"

namespace dt
{
valid_edit initial_edit (const decoded_image &image);
// the original of an edit, with the colors that the edit gives it. the
// resources hold both files
decoded_image decode_original (const edit &image,
                               const revision_resources &available,
                               const decode_admission &admit = {});
pixel_rect photo_bounds (const edit &image, const decoded_image &original,
                         const render_options &options = {});
// the complete input of a stack, which is the whole sensor or the picture
operation_frame original_frame (const decoded_image &original);
// the picture once it is rgb, before any change of its frame
operation_frame photo_frame (const decoded_image &original);

// between the full input of one instance and the picture that options show.
// only geometry downstream of the instance moves a point
struct edit_projection
{
  input_area bounds;
  transform<space::input, space::shown> map;

  edit_projection (const edit &image, instance_id instance,
                   operation_frame original,
                   const render_options &options = {});
  point_in<space::shown> forward (point_in<space::input> input) const;
  point_in<space::input> reverse (point_in<space::shown> shown) const;
  // fractions of the bounds
  point_in<space::shown> forward (mask_point input) const;
  mask_point normalize (point_in<space::shown> shown) const;
};

struct prepared_photo
{
  // stages share an original if they give it the same colors
  struct binding
  {
    source_id source;
    dt_colorspaces_color_profile_type_t working, profile;
    std::optional<asset_id> icc;
    explicit binding (const edit &image);
    auto operator<=> (const binding &) const = default;
  };
  // the plan points to the facts of these originals
  std::map<binding, std::shared_ptr<const decoded_image>> inputs;
  prepared_render plan;

  const decoded_image &source (const prepared_stage &stage) const;
};

// resolve nested originals and everything that is measured in complete ones
// once, before selecting windows
prepared_photo prepare_photo (request_ptr request,
                              const decoded_image &original,
                              const decode_admission &admit = {},
                              const decode_admission &analysis = {},
                              std::stop_token stop = {});
// the windows are those of render_input, or none for complete frames
render_input prepare_input (const prepared_stage &stage,
                            const decoded_image &input,
                            std::vector<pixel_rect> windows = {});
// complete frames, on the device of the plan
device_result<evaluated_image> evaluate_photo (const prepared_photo &photo,
                                               const memory_budget &budget
                                               = memory_budget (SIZE_MAX));
// on the host
evaluated_image evaluate_photo (request_ptr request,
                                const decoded_image &original);
}
