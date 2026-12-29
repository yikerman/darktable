/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"
#include "core/decoded_image.h"
#include "core/encoded_image.h"
#include "core/interpolation.h"
#include "ir/revision_refs.h"
#include <set>

namespace dt
{
struct output_variables;

enum class render_purpose
{
  preview,
  thumbnail,
  export_file
};
enum class render_quality
{
  full,
  proxy
};

// what decoded samples depend on. edits with the same one share an original
struct decode_binding
{
  source_id source;
  // of samples that are rgb. a sensor keeps its own colors until demosaic, so
  // the working space and the profile of the edit are not in its samples
  dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_NONE,
                                      profile = DT_COLORSPACE_NONE;
  std::optional<asset_id> icc{};

  explicit decode_binding (const edit &image);
  explicit decode_binding (const decoded_image &original);
  auto operator<=> (const decode_binding &) const = default;
};

bool supports_input (const edit &image, const input_facts &facts);

// whether the samples were decoded for this edit, in their full quality, and
// their file has what the edit recorded of it
bool matches (const edit &image, const decoded_image &original);

// a diagnostic picture replaces the blended result of one operation
struct operation_view
{
  instance_id id;
  operation_fields fields;
  bool monitor_codes = false;
  float mask_scale = 1; // geometry transports normalized coverage
  bool operator== (const operation_view &) const = default;
};

// a view of the operation with the settings S
template <operation_settings S>
operation_view
view_of (instance_id id, const auto &view)
{
  operation_view result{
    id, present (operation (S::name).view).write (typed_settings (view))
  };
  if constexpr (requires { view.monitor_codes (); })
    result.monitor_codes = view.monitor_codes ();
  if constexpr (requires { view.mask_scale; })
    result.mask_scale = view.mask_scale;
  return result;
}

enum class dither
{
  none,
  automatic
};
enum class measurement_kind
{
  picker,
  histogram,
  waveform,
  range
};
enum class measurement_space
{
  working,
  delivery,
  proof,
  linear_rec709,
  lab,
  lch,
  input_rgb // native RGB at the selected step, before color conversion if
            // pending
};

enum class measurement_grid
{
  native,
  preview
};

enum class rgb_range_source
{
  all,
  luminance,
  maximum,
  average,
  sum,
  norm,
  power,
  red,
  green,
  blue
};

struct measurement_request
{
  measurement_kind kind;
  measurement_space space;
  pixel_rect region;
  std::optional<instance_id> through{};
  bool before = false;
  // an empty region measures the whole input of a range request
  rgb_range_source range = rgb_range_source::all;
  bool denoise = false;
  // a step's region and reduction can use the preview lattice before the
  // final resize. measurements without a step always use the output grid
  measurement_grid grid = measurement_grid::native;
  bool operator== (const measurement_request &) const = default;
};

struct channel_view
{
  instance_id id;
  guide from;
  mask_channel component;
  bool operator== (const channel_view &) const = default;
};

using operation_readings = std::map<instance_id, typed_settings>;

struct gamut_warning
{
  int colorscheme = 1;
  float lower = -12.69f, upper = 99.99f; // EV below white and percent of peak
  bool operator== (const gamut_warning &) const = default;
};

struct raw_warning
{
  int mode = 0, colorscheme = 0;
  float threshold = 1;
  bool operator== (const raw_warning &) const = default;
};

struct render_options
{
  pixel_rect region;
  sample_grid grid{};
  render_purpose purpose = render_purpose::preview;
  render_quality quality = render_quality::full;
  sample_format format{ color_model::rgb, channel_role::alpha };
  precision depth = precision::f32;
  dither dithering = dither::none;
  std::optional<instance_id> through{};
  // instances of this edit whose change of frame the view leaves out, such as
  // a crop while its edges are adjusted
  std::set<instance_id> unframed{};
  // retain this warp, including the part outside its adjustable crop
  std::optional<instance_id> uncropped{};
  std::optional<mask_id> plane{};
  std::optional<operation_view> view{};
  std::optional<display_targets> display{};
  std::vector<measurement_request> measurements{};
  bool detail = false;
  std::optional<channel_view> channel{};
  bool show_mask = false;
  float mask_mix = .3f;
  bool false_color = true;
  interpolation_filters filters{};
  std::set<instance_id> readings{};
  std::optional<gamut_warning> gamut{};
  std::optional<raw_warning> raw{};
  bool scope = false;
  std::shared_ptr<const output_variables> variables{};
  bool all_masks = false;
  bool resize_early = false;
  std::optional<instance_id> suppress_mask{};

  bool
  mask_view () const
  {
    return view && show_mask;
  }
};

inline bool
uses_variables (const edit &image,
                const std::optional<channel_view> &probe = {})
{
  for (const auto &item : image.stack)
    if (operation (item.params.name).uses_variables)
      {
        if (item.enabled
            || (probe && probe->id == item.id
                && probe->from == guide::candidate))
          return true;
        // a disabled producer can still feed a downstream or requested mask
        for (const auto &[id, part] : image.masks)
          if (part.producer == item.id && part.reads (guide::candidate))
            return true;
      }
  return false;
}

// show the frame at the input of an instance: leave out every change of frame
// from there on. no effect if the edit lacks the instance
void unframe (render_options &options, const edit &image, instance_id from);

struct render_request
{
  revision_closure closure;
  bound_target delivery;
  render_options options;
  std::optional<typed_settings> view{}; // validated settings of options.view

  const pinned_source &original () const;
  bool
  warns_output () const
  {
    return options.gamut && !delivery.linear_rgb
           && delivery.model != color_model::xyz;
  }
};

// a view owns its request_id separately. reusing a render never authorizes a
// callback.
using request_ptr = std::shared_ptr<const render_request>;
request_ptr capture_request (const valid_edit &root,
                             const revision_resources &available,
                             render_options options,
                             std::optional<bound_target> replacement = {});
}
