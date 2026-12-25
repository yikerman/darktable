/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/evaluate.h"
#include "codecs/render_assets.h"
#include "runtime/coverage.h"
#include "runtime/delivery.h"
#include "runtime/operation.h"
#include "runtime/point.h"
#include "runtime/secondary.h"
#include "runtime/support.h"

#include <stdexcept>

namespace dt
{
static image_buffer
_convert (const image_buffer &input, color_conversion conversion,
          dt_colorspaces_color_profile_type_t working, device_chain *chain)
{
  switch (conversion)
    {
    case color_conversion::none:
      return input;
    case color_conversion::rgb_to_lab:
      return rgb_to_lab (input, working, chain);
    case color_conversion::lab_to_rgb:
      return lab_to_rgb (input, working, chain);
    }
  throw std::invalid_argument ("unknown conversion");
}

static image_buffer
_apply (const image_buffer &input, const prepared_step &step,
        const settings &params, const render_input &source, const edit &image,
        const bound_target &target, pixel_rect domain, device_chain *chain)
{
  if (step.transform)
    return apply_exposure (input, *step.transform, chain);
  if (auto *contrast = std::get_if<color_contrast> (&params))
    return apply_color_contrast (input, *contrast, chain);
  if (auto *balance = std::get_if<white_balance> (&params))
    return apply_white_balance (input, *balance, {});
  if (auto *adapt = std::get_if<calibration> (&params))
    return apply_calibration (input, image.working, *adapt,
                              step.followed_balance,
                              source.camera.value_or (camera_profile{}));
  if (auto *tone = std::get_if<sigmoid_settings> (&params))
    return apply_sigmoid_ratio (input, target, *tone);
  if (auto *filter = std::get_if<blur> (&params))
    return apply_blur (input, *filter, input.bounds (), chain);
  if (auto *noise = std::get_if<seeded_noise> (&params))
    return apply_noise (input, *noise, input.bounds (), chain);
  if (auto *patch = std::get_if<clone_patch> (&params))
    {
      required_input (params,
                      { tag<space::input> (domain), input.grid ().scale },
                      tag<space::output> (input.bounds ()));
      return apply_clone (input, *patch, input.bounds (), chain);
    }
  throw std::invalid_argument ("operation unavailable for this input");
}

static observation
_observe (const render_request &request, const image_buffer &image,
          const measurement_request &measurement)
{
  if (measurement.space == measurement_space::working)
    return measure (image, measurement);
  if (measurement.space == measurement_space::lab)
    return measure (rgb_to_lab (image.crop (measurement.region),
                                request.closure.root->working),
                    measurement);
  if (measurement.space == measurement_space::linear_rec709)
    {
      const auto working = request.closure.root->working;
      if (working == DT_COLORSPACE_LIN_REC709)
        return measure (image, measurement);
      auto patch = image.crop (measurement.region);
      return measure (
          lab_to_rgb (rgb_to_lab (patch, working), DT_COLORSPACE_LIN_REC709),
          measurement);
    }
  if (measurement.space == measurement_space::proof)
    return measure (make_frame (request, { image, {} }).pixels, measurement);
  auto delivery = request;
  delivery.options.display.reset ();
  return measure (encode_frame (make_frame (delivery, { image, {} })),
                  measurement);
}

static evaluated_image
_stage (const prepared_render &plan, const prepared_stage &stage,
        const render_input &input,
        const std::map<std::size_t, image_buffer> &layers, pixel_rect region,
        device_chain *chain = nullptr)
{
  const auto &request = *plan.request;
  const auto &options = request.options;
  const bool root = &stage == &plan.stages.back ();
  const edit &image = *stage.image;
  if (input.source != image.source)
    throw std::invalid_argument ("wrong source for stage");
  auto current = input.pixels;
  auto domain = input.domain.value_or (current.bounds ());
  auto detail = input.detail;
  coverage_planes planes;
  std::vector<observation> readings (root ? options.measurements.size () : 0);
  auto map_to = [&] (const grid_map &map, pixel_rect window)
    {
      auto result = transport ({ current, planes }, map, window).value ();
      current = std::move (result.pixels);
      planes = std::move (result.masks);
      if (detail)
        detail = transport ({ *detail, {} }, map, window)->pixels;
      domain = map.bounds ();
    };
  const auto run = [&] (const image_buffer &in, const bound_operation &op,
                        const operation_context &context)
    {
      return chain ? apply_operation (*chain, in, op, context)
                   : run_operation (in, op, context, plan.device,
                                    memory_budget (SIZE_MAX), plan.stop)
                         .pixels;
    };
  const auto produce
      = [&] (const prepared_step &step, const image_buffer *candidate)
    {
      const mask_domain frame{ domain, image.working,
                               detail ? &*detail : nullptr };
      for (const auto id : step.produce)
        {
          const auto &part = image.masks.at (id);
          std::optional<image_buffer> raster;
          if (const auto *asset = std::get_if<asset_id> (&part.value);
              asset && part.enabled)
            raster
                = decode_raster (request.closure.resources.assets.at (*asset),
                                 current.bounds ());
          planes.emplace (id, make_coverage (part, current, candidate, planes,
                                             raster ? &*raster : nullptr,
                                             chain, frame));
        }
    };
  if (input.first_step)
    {
      const auto &demosaiced = stage.steps[input.first_step - 1];
      produce (demosaiced, &current);
      for (auto id : demosaiced.release)
        planes.erase (id);
    }
  for (std::size_t i = input.first_step; i < stage.steps.size (); ++i)
    {
      check_canceled (plan.stop);
      const auto &step = stage.steps[i];
      if (current.format () != step.input)
        throw std::invalid_argument ("wrong input sample format");
      const instance &item = image.stack[step.index];
      const bool viewed = root && options.view && options.view->id == item.id;
      for (auto index : step.measurements)
        if (options.measurements[index].before)
          readings[index]
              = _observe (request, current, options.measurements[index]);
      const auto &op = step.bound;
      const bool moves = op && op->spec->geometry;
      const operation_frame frame{ tag<space::input> (domain),
                                   current.grid ().scale };
      if (moves && step.apply)
        {
          // masks and detail follow the photograph into the new frame
          const auto to = op->geometry (frame).bounds;
          const operation_context context{
            .frame = frame,
            .window = input.windows.empty ()
                          ? to
                          : tag<space::output> (input.windows[i + 1]),
            .working = image.working,
            .delivery = &request.delivery
          };
          current = run (current, *op, context);
          for (auto &[id, plane] : planes)
            if (plane)
              plane = run (*plane, *op, context);
          if (detail)
            detail = run (*detail, *op, context);
          domain = to;
        }

      std::optional<image_buffer> candidate;
      if (moves)
        candidate = current;
      else if (step.candidate)
        {
          const auto in = _convert (current, step.enter, image.working, chain);
          if (op)
            {
              const operation_context context{
                .frame = frame,
                .window = tag<space::output> (in.bounds ()),
                .working = image.working,
                .delivery = &request.delivery,
                .assets = &request.closure.resources.assets,
                .view = viewed ? &*plan.view : nullptr
              };
              candidate = _convert (run (in, *op, context), step.leave,
                                    image.working, chain);
            }
          else if (step.secondary)
            candidate = apply_overlay (
                in, domain, layers.at (*step.secondary),
                plan.stages[*step.secondary].image->working, image.working);
          else
            candidate = _convert (_apply (in, step, item.params, input, image,
                                          request.delivery, domain, chain),
                                  step.leave, image.working, chain);
        }
      produce (step, candidate ? &*candidate : nullptr);
      if (step.apply)
        current = viewed
                          || (!item.coverage && item.opacity == 1
                              && item.mode == DEVELOP_BLEND_NORMAL2)
                      ? *candidate
                      : blend_scene (current, *candidate, item, planes, chain,
                                     image.working);
      for (const auto id : step.release)
        planes.erase (id);
      for (auto index : step.measurements)
        if (!options.measurements[index].before)
          readings[index]
              = _observe (request, current, options.measurements[index]);
    }

  if (current.format ().model != color_model::rgb)
    throw std::invalid_argument ("expected working RGB");
  if (!root || chain)
    return { current, {} };
  if (current.grid () != options.grid)
    {
      const grid_map mapping (domain, 1, options.grid);
      map_to (mapping,
              options.measurements.empty () ? region : mapping.bounds ());
    }
  for (std::size_t i = 0; i < options.measurements.size (); ++i)
    if (!options.measurements[i].through)
      readings[i] = _observe (request, current, options.measurements[i]);

  auto plane = options.plane ? planes.at (*options.plane) : std::nullopt;
  if (plane)
    plane = plane->crop (region);
  if (!options.detail)
    detail.reset ();
  if (detail)
    detail = detail->crop (region);
  if (options.format.role == channel_role::coverage)
    {
      if (!plane)
        throw std::invalid_argument ("requested coverage is inactive");
      return { *plane, plane, detail, std::move (readings) };
    }
  return { current.crop (region), plane, detail, std::move (readings) };
}

static bool
_resident (const prepared_render &plan, const render_input &input)
{
  const auto &options = plan.request->options;
  if (plan.device == backend::cpu || options.plane || options.detail
      || options.grid != input.pixels.grid ())
    return false;
  const auto &stage = plan.stages.back ();
  bool writes = false;
  for (std::size_t i = input.first_step; i < stage.steps.size (); ++i)
    {
      const auto &step = stage.steps[i];
      writes |= step.apply;
      if (!step.candidate)
        continue;
      const auto &p = stage.image->stack[step.index].params;
      if (!step.transform && !std::holds_alternative<operation_values> (p)
          && !std::holds_alternative<color_contrast> (p)
          && !std::holds_alternative<blur> (p)
          && !std::holds_alternative<seeded_noise> (p)
          && !std::holds_alternative<clone_patch> (p))
        return false;
    }
  return writes;
}

evaluated_image
evaluate_window (const prepared_render &plan, const render_input &input,
                 pixel_rect region, device_stats *execution,
                 std::size_t device_limit)
{
  const auto &stage = plan.stages.back ();
  if (!_resident (plan, input))
    return _stage (plan, stage, input, {}, region);
  auto result = run_device (
      plan.device, memory_budget (device_limit), plan.stop,
      [&] (device_chain &chain)
        { return _stage (plan, stage, input, {}, region, &chain).pixels; });
  if (execution)
    *execution = result.stats;
  return { result.pixels.crop (region), {} };
}

evaluated_image
evaluate_cpu (const prepared_render &plan, const render_input &input,
              const std::map<revision_id, render_input> &secondary,
              std::size_t retained_limit)
{
  // dependency order makes a local self-view an earlier evaluation of the same
  // original. no recursive renderer or lookup of a live version is needed.
  std::map<std::size_t, image_buffer> layers;
  for (std::size_t i = 0; i + 1 < plan.stages.size (); ++i)
    {
      const auto &stage = plan.stages[i];
      if (stage.key.revision && !secondary.contains (*stage.key.revision))
        throw std::invalid_argument ("missing secondary input");
      const auto &source
          = stage.key.revision ? secondary.at (*stage.key.revision) : input;
      const auto bytes = source.pixels.raw ()->size_in_bytes ();
      if (bytes > retained_limit)
        throw std::bad_alloc ();
      retained_limit -= bytes;
      layers.emplace (
          i, _stage (plan, stage, source, layers, source.pixels.bounds ())
                 .pixels);
      std::erase_if (
          layers,
          [&] (const auto &entry)
            {
              if (plan.stages[entry.first].last_reader != i)
                return false;
              const auto &key = plan.stages[entry.first].key;
              const auto &original
                  = key.revision ? secondary.at (*key.revision) : input;
              retained_limit += original.pixels.raw ()->size_in_bytes ();
              return true;
            });
    }
  return _stage (plan, plan.stages.back (), input, layers,
                 plan.request->options.region);
}
}
