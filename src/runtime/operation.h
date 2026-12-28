/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"
#include "core/decoded_image.h"
#include "core/interpolation.h"
#include "ir/edit_binding.h"
#include "ir/request.h"
#include "runtime/device.h"
#include <variant>

namespace dt
{
struct raw_histogram;
struct camera_profile;

struct operation_context;

struct operation_guide
{
  image_buffer pixels;
  // only a completed, budgeted host plane may outlive the device chain
  std::shared_ptr<const image_buffer> retained{};
};

using guide_lookup = std::function<operation_guide (
    device_chain &, const operation_context &, const operation_values &,
    bool retain, const std::function<image_buffer ()> &compute)>;

struct operation_context
{
  operation_frame frame; // of the complete input
  // the output to compute. it is the window of the input, unless the
  // operation has geometry
  output_area window;
  dt_colorspaces_color_profile_type_t working;
  // the profile that an edit gives to a sensor in place of its matrix
  const camera_profile *camera = nullptr;
  // of a picture that an operation makes from a mosaic
  sample_format rgb{ color_model::rgb, channel_role::alpha };
  sensor_levels saturation{ 1, 1, 1, 1 }; // of the input
  sensor_levels sensor_gains{ 1, 1, 1, 1 }; // of the original mosaic
  const bound_target *delivery = nullptr;
  const std::map<asset_id, pinned_asset> *assets = nullptr;
  const raw_histogram *histogram = nullptr; // see operation_spec::histogram
  // the picture of a layer_source, complete and in the working space
  const image_buffer *layer = nullptr;
  const typed_settings *view = nullptr; // see operation_spec::view
  source_id source{};
  render_purpose purpose = render_purpose::preview;
  interpolation_filters filters{};
  // owned by this evaluation. the operation and its panel agree on the type
  std::optional<typed_settings> *reading = nullptr;
  std::optional<image_buffer> *raster = nullptr;
  // during preparation, charge storage kept for all tiles and temporary
  // workspace
  decode_admission retain{}, scratch{};
  instance_id instance{};
  const guide_lookup *guides = nullptr;
};

// an operation computes its picture with a function of its own settings:
// image_buffer NAME (device_chain &, const image_buffer &input,
//                    const NAME_settings &, const operation_context &);
using operation_kernel
    = image_buffer (device_chain &, const image_buffer &,
                    const typed_settings &, const operation_context &);

// reduces the complete input in the operation's own model on a worker
using input_analysis = std::function<typed_settings (
    device_chain &, const image_buffer &, const bound_operation &,
    const operation_context &, const memory_budget &, std::stop_token)>;

// REPORT measures the complete, unblended input in the operation's own model
using operation_report
    = typed_settings (device_chain &, const image_buffer &,
                      const typed_settings &, const operation_context &);

template <auto Function> struct erased_kernel;
template <class R, class T,
          R (*Function) (device_chain &, const image_buffer &, const T &,
                         const operation_context &)>
struct erased_kernel<Function>
{
  static R
  run (device_chain &chain, const image_buffer &input,
       const typed_settings &settings, const operation_context &context)
  {
    return Function (chain, input, settings.as<T> (), context);
  }
};

// a whole-input measurement resolves settings once before applying them to
// local windows. RESOLVE takes the complete sensor, RGB_RESOLVE also takes
// the device chain as its first argument
// NAME_settings NAME_resolve (const image_buffer &complete,
//                             const NAME_settings &,
//                             const operation_context &);
// NAME of the resolved settings on a window equals this window of the whole
// PREPARE resolves RGB settings once on the complete frame without image
// samples. HISTOGRAM uses the same signature with context.histogram
struct rgb_domain
{
  device_chain &chain;
  const image_buffer &pixels;
};
using resolver_input
    = std::variant<std::monostate, std::reference_wrapper<const image_buffer>,
                   rgb_domain>;
using operation_resolver
    = typed_settings (resolver_input, const typed_settings &,
                      const operation_context &);

template <auto Function> struct erased_resolver;
template <class T, T (*Function) (const image_buffer &, const T &,
                                  const operation_context &)>
struct erased_resolver<Function>
{
  static typed_settings
  run (resolver_input complete, const typed_settings &settings,
       const operation_context &context)
  {
    return typed_settings (Function (
        std::get<std::reference_wrapper<const image_buffer>> (complete).get (),
        settings.as<T> (), context));
  }
};

template <class T, T (*Function) (device_chain &, const image_buffer &,
                                  const T &, const operation_context &)>
struct erased_resolver<Function>
{
  static typed_settings
  run (resolver_input input, const typed_settings &settings,
       const operation_context &context)
  {
    const auto &[chain, pixels] = std::get<rgb_domain> (input);
    return typed_settings (
        Function (chain, pixels, settings.as<T> (), context));
  }
};

template <class T, T (*Function) (const T &, const operation_context &)>
struct erased_resolver<Function>
{
  static typed_settings
  run (resolver_input, const typed_settings &settings,
       const operation_context &context)
  {
    return typed_settings (Function (settings.as<T> (), context));
  }
};

// from the generated list of src/ops, like operations()
operation_kernel &kernel_for (std::string_view name);
operation_report *report_for (std::string_view name);
operation_resolver *resolver_for (std::string_view name); // or null
image_buffer apply_operation (device_chain &chain, const image_buffer &input,
                              const bound_operation &op,
                              const operation_context &context);
// the same in a chain of its own
device_result<image_buffer>
run_operation (const image_buffer &input, const bound_operation &op,
               const operation_context &context, backend target,
               const memory_budget &budget, std::stop_token stop = {});
}
