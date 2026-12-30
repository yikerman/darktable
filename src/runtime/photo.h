/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/evaluate.h"

namespace dt
{
input_color initial_color (const input_traits &input);
valid_edit initial_edit (const decoded_image &image);
bool has_dng_look (const input_facts &facts);
// test a new assignment before decoding with it. older edits can name DNG
// calibration without a forward matrix or a hue map
bool input_profile_fits (const valid_edit &image, const input_facts &facts,
                         const std::map<asset_id, pinned_asset> &assets,
                         bool legacy_look = false);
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

control_projection controls_before (const edit &image, instance_id id,
                                    operation_frame original);

struct frame_projection;
std::shared_ptr<const frame_projection> prepare_projection (
    const render_request &request, const decoded_image &original,
    const std::function<memory_budget::claim (std::size_t)> &reserve);

// between the full input of one instance and the picture that options show.
// only geometry downstream of the instance moves a point
struct edit_projection
{
  input_area bounds;
  transform<space::input, space::shown> map;

  edit_projection (const edit &image, instance_id instance,
                   operation_frame original,
                   const render_options &options = {});
  edit_projection (const std::shared_ptr<const frame_projection> &path,
                   std::size_t first);
  point_in<space::shown> forward (point_in<space::input> input) const;
  point_in<space::input> reverse (point_in<space::shown> shown) const;
  // fractions of the bounds
  point_in<space::shown> forward (mask_point input) const;
  mask_point normalize (point_in<space::shown> shown) const;
};

std::optional<edit_projection>
project_instance (const std::shared_ptr<const frame_projection> &path,
                  const render_request &request, instance_id id,
                  const instance *absent = nullptr);

// controls attached to a fixed-bounds warp skip their own displacement
struct warp_projection
{
  control_projection before;
  edit_projection after;
  double scale;
  bool current;
};

bool same_control_input (const valid_edit &shown, const valid_edit &live,
                         const instance &item,
                         const render_options &options = {});
std::optional<warp_projection>
project_warp (const std::shared_ptr<const frame_projection> &path,
              const render_request &request, const valid_edit &live,
              const instance &item);

struct prepared_photo
{
  // the plan points to the facts of these originals
  std::map<decode_binding, std::shared_ptr<const decoded_image>> inputs;
  prepared_render plan;

  const decoded_image &source (const prepared_stage &stage) const;
};

// drawing() copies the knots, then masks/draw.cc:52-57 holds the outline
// beside its Halide table
inline std::size_t
stroke_scratch (const stroke &path, pixel_rect domain)
{
  return sizeof (mask_knot) * path.knots.size ()
         + 2 * sizeof (stroke_vertex) * stroke_vertices (path, domain);
}

// resolve nested originals and everything that is measured in complete ones
// once, before selecting windows
prepared_photo prepare_photo (request_ptr request,
                              const decoded_image &original,
                              const decode_admission &admit = {},
                              const decode_admission &analysis = {},
                              std::stop_token stop = {}, bool before = false);
// the windows are those of render_input, or none for complete frames
render_input prepare_input (const prepared_stage &stage,
                            const decoded_image &input,
                            std::vector<pixel_rect> windows = {});
// complete frames, on the device of the plan
device_result<evaluated_image>
evaluate_photo (const prepared_photo &photo,
                const memory_budget &budget = memory_budget (SIZE_MAX),
                const guide_lookup *guides = nullptr);
// on the host
evaluated_image evaluate_photo (request_ptr request,
                                const decoded_image &original);
}
