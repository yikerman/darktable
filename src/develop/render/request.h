/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/bound_target.h"
#include "common/revision_refs.h"
#include "develop/exposure_edit.h"
#include "develop/render/buffer.h"
#include <set>
#include <stdexcept>

namespace dt
{
enum class render_purpose { preview, thumbnail, export_file };
enum class render_quality { full, proxy };
enum class precision { u8, u10, u12, u16, f16, f32 };

constexpr bool floating_point(precision depth)
{
  return depth == precision::f16 || depth == precision::f32;
}

constexpr int sample_bits(precision depth)
{
  switch(depth)
  {
    case precision::u8: return 8;
    case precision::u10: return 10;
    case precision::u12: return 12;
    case precision::u16:
    case precision::f16: return 16;
    case precision::f32: return 32;
  }
  throw std::invalid_argument("unknown sample precision");
}

// a diagnostic picture replaces the blended result of one operation
struct operation_view
{
  instance_id id;
  operation_fields fields;
  bool operator==(const operation_view &) const = default;
};

enum class dither { none, automatic };
enum class measurement_kind { picker, histogram, waveform };
enum class measurement_space { working, delivery, proof, linear_rec709, lab };

struct measurement_request
{
  measurement_kind kind;
  measurement_space space;
  pixel_rect region;
  std::optional<instance_id> through{};
  bool before = false;
  bool operator==(const measurement_request &) const = default;
};

struct render_options
{
  pixel_rect region;
  sample_grid grid{};
  render_purpose purpose = render_purpose::preview;
  render_quality quality = render_quality::full;
  sample_format format{color_model::rgb, channel_role::alpha};
  precision depth = precision::f32;
  dither dithering = dither::none;
  std::map<source_id, exposure_facts> exposure{};
  std::optional<instance_id> through{};
  // instances of this edit whose change of frame the view leaves out, such as
  // a crop while its edges are adjusted
  std::set<instance_id> unframed{};
  std::optional<mask_id> plane{};
  std::optional<operation_view> view{};
  std::optional<display_targets> display{};
  std::vector<measurement_request> measurements{};
  bool detail = false;
};

// show the frame at the input of an instance: leave out every change of frame from
// there on. no effect if the edit lacks the instance
void unframe(render_options &options, const edit &image, instance_id from);

struct render_request
{
  revision_closure closure;
  bound_target delivery;
  render_options options;

  const pinned_source &original() const;
};

// a view owns its request_id separately. reusing a render never authorizes a callback.
using request_ptr = std::shared_ptr<const render_request>;
request_ptr capture_request(std::shared_ptr<const edit> root, const revision_resources &available,
                            render_options options, std::optional<bound_target> replacement = {});
}
