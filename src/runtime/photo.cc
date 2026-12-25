/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/photo.h"
#include "codecs/input.h"
#include "ops/demosaic/process.h"
#include "runtime/spatial.h"

#include <algorithm>
#include <ranges>
#include <stdexcept>

namespace dt
{
edit
initial_edit (const decoded_image &image)
{
  edit value{};
  value.source = image.source;
  if (image.facts.mosaic ())
    {
      value.input = image.facts.kind ();
      auto method = default_demosaic (value.input);
      method.sensitivity = capture_sensitivity (image.facts);
      white_balance wb;
      if (auto neutral = image.facts.as_shot_neutral)
        for (int c = 0; c < 3; ++c)
          wb.gains[c] = (*neutral)[1] / (*neutral)[c];
      if (value.input == input_kind::four_color)
        wb.gains[3]
            = (*image.facts.as_shot_neutral)[1] / image.facts.fourth->neutral;
      const bool mono = value.input == input_kind::monochrome;
      value.stack = { { instance_id{ 1 }, raw_prepare{} },
                      { instance_id{ 2 }, wb },
                      { instance_id{ 3 }, method },
                      { instance_id{ 4 },
                        default_exposure (true, true, mono,
                                          image.facts.baseline_exposure) } };
      if (mono)
        value.stack.erase (value.stack.begin () + 1);
    }
  else
    value.working = image.facts.working;
  return value;
}

exposure_facts
camera_exposure (const decoded_image &image)
{
  return { image.facts.camera_bias, 0, image.integer_mosaic () };
}

operation_frame
photo_frame (const decoded_image &original)
{
  if (original.facts.mosaic ())
    return { tag<space::input> (
        grid_map (original.facts.active, original.facts.exif_orientation)
            .bounds ()) };
  const auto &rgb = original.rgb ();
  return { tag<space::input> (rgb.bounds ()), rgb.grid ().scale };
}

static bool
_reframes (const instance &item, const render_options &options)
{
  return item.enabled && !options.unframed.contains (item.id)
         && reframes (item.params);
}

pixel_rect
photo_bounds (const edit &image, const decoded_image &original,
              const render_options &options)
{
  auto frame = photo_frame (original);
  for (const auto &item : image.stack)
    {
      if (_reframes (item, options))
        frame.bounds = next (change_of_frame (item.params, frame).bounds);
      if (item.id == options.through)
        break;
    }
  if (options.grid == sample_grid{})
    return frame.bounds;
  return grid_map (frame.bounds, 1, options.grid).bounds ();
}

edit_projection::edit_projection (const edit &image, instance_id instance,
                                  operation_frame frame,
                                  const render_options &options)
    : bounds (frame.bounds)
{
  std::optional<frame_change> after;
  for (const auto &item : image.stack)
    {
      if (item.id == instance)
        {
          bounds = frame.bounds;
          after = unchanged (frame.bounds);
        }
      if (_reframes (item, options))
        {
          const auto change = change_of_frame (item.params, frame);
          if (after)
            after = *after | change;
          frame.bounds = next (change.bounds);
        }
      if (item.id == options.through)
        break;
    }
  map = after.value_or (unchanged (frame.bounds))
        | (options.grid == sample_grid{}
               ? unchanged<space::shown> (frame.bounds)
               : grid_map (frame.bounds, 1, options.grid));
}

point_in<space::shown>
edit_projection::forward (point_in<space::input> p) const
{
  return map.forward (p);
}

point_in<space::input>
edit_projection::reverse (point_in<space::shown> p) const
{
  return map.reverse (p);
}

point_in<space::shown>
edit_projection::forward (mask_point p) const
{
  return forward (
      point_in<space::input>{ bounds.x + p.x * bounds.width - .5,
                              bounds.y + p.y * bounds.height - .5 });
}

mask_point
edit_projection::normalize (point_in<space::shown> shown) const
{
  const auto p = reverse (shown);
  return { float ((p.x - bounds.x + .5) / bounds.width),
           float ((p.y - bounds.y + .5) / bounds.height) };
}

render_input
prepare_input (const prepared_stage &stage, const decoded_image &input,
               bool detail, std::optional<pixel_rect> window,
               sensor_execution execution)
{
  const auto &image = *stage.image;
  if (input.source != image.source
      || input.facts.quality != decode_quality::full
      || input.facts.kind () != image.input)
    throw std::invalid_argument ("wrong source or quality for edit");
  if (image.input == input_kind::rgb)
    {
      if (input.facts.working != image.working)
        throw std::invalid_argument ("wrong working space");
      return { input.source,
               window ? input.rgb ().crop (*window) : input.rgb (),
               0,
               {},
               {},
               input.rgb ().bounds () };
    }

  for (const auto &step : stage.steps)
    for (auto id : step.produce)
      {
        const auto &part = image.masks.at (id);
        detail |= part.enabled && part.refine.details != 0;
      }
  auto sensor = render_sensor (stage, input, detail, window, execution);
  const auto bounds
      = grid_map (input.facts.active, input.facts.exif_orientation).bounds ();
  return { input.source,  std::move (sensor.pixels), sensor.next_step,
           sensor.camera, std::move (sensor.detail), bounds };
}

const decoded_image &
prepared_photo::source (const prepared_stage &stage) const
{
  return inputs.at ({ stage.image->source, stage.image->working });
}

prepared_photo
prepare_photo (request_ptr request, const decoded_image &original,
               const decode_admission &admit, const decode_admission &analysis,
               std::stop_token stop)
{
  // decode each demanded source in its requested space once. a nested stage
  // never follows a filename or a catalog head after submission.
  const auto &closure = request->closure;
  using key = prepared_photo::binding;
  std::map<key, decoded_image> inputs;
  if (original.source != closure.root->source)
    throw std::invalid_argument ("wrong source for edit");
  inputs.emplace (key{ original.source, closure.root->working }, original);
  for (const auto &[id, image] : closure.resources.revisions)
    {
      const key binding{ image->source, image->working };
      if (!inputs.contains (binding))
        inputs.emplace (
            binding,
            decode_source (*closure.resources.originals.at (image->source),
                           decode_quality::full, image->working, admit));
    }

  auto captured = std::make_shared<render_request> (*request);
  for (const auto &[binding, input] : inputs)
    captured->options.exposure.try_emplace (input.source,
                                            camera_exposure (input));
  auto plan = prepare_render (std::move (captured));
  plan.stop = stop;
  std::map<source_id, raw_histogram> histograms;
  for (auto &stage : plan.stages)
    {
      const auto &image = *stage.image;
      const auto &decoded = inputs.at ({ image.source, image.working });
      if (decoded.facts.mosaic ())
        prepare_sensor (stage, decoded, admit, analysis, stop);
      // self-views and external overlays can demand different prefixes of
      // the same revision. share the measurement, resolve each use separately.
      for (auto &step : stage.steps)
        if (step.analysis == analysis_domain::full_raw)
          {
            if (!histograms.contains (image.source))
              {
                // histogram_raw keeps a 65536-bin partial per 64-row stripe on
                // CPU
                if (analysis)
                  analysis (
                      (1
                       + (std::size_t (decoded.facts.active.height) + 63) / 64)
                      * 65536 * sizeof (std::uint32_t));
                histograms.emplace (image.source, analyze_raw (decoded));
              }
            const auto &params
                = std::get<exposure> (image.stack[step.index].params);
            const auto ev = deflicker_ev (histograms.at (image.source),
                                          image.source, params);
            step.transform
                = resolve_exposure (params, camera_exposure (decoded), ev);
            if (!step.transform)
              throw std::invalid_argument ("invalid measured exposure");
          }
    }
  return { std::move (plan), std::move (inputs) };
}

evaluated_image
evaluate_photo (const prepared_photo &photo, std::size_t retained_limit)
{
  const auto &plan = photo.plan;
  std::map<revision_id, render_input> nested;
  for (const auto &stage : plan.stages)
    if (stage.key.revision && !nested.contains (*stage.key.revision))
      nested.emplace (*stage.key.revision,
                      prepare_input (stage, photo.source (stage), false));
  const auto &root = plan.stages.back ();
  auto input
      = prepare_input (root, photo.source (root), plan.request->options.detail,
                       {}, { plan.device, retained_limit, plan.stop });
  return evaluate_cpu (plan, input, nested, retained_limit);
}

evaluated_image
evaluate_photo (request_ptr request, const decoded_image &original,
                std::size_t retained_limit)
{
  return evaluate_photo (prepare_photo (std::move (request), original),
                         retained_limit);
}
}
