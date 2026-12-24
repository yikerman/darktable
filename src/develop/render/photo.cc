/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/photo.h"
#include "develop/render/spatial.h"

#include <algorithm>
#include <stdexcept>

namespace dt
{
edit initial_edit(const decoded_image &image)
{
  edit value{};
  value.source = image.source;
  if(image.facts.decoder == image_decoder::bayer)
  {
    value.input = input_kind::bayer;
    white_balance wb;
    if(auto neutral = image.facts.as_shot_neutral)
      for(int c = 0; c < 3; ++c) wb.gains[c] = (*neutral)[1] / (*neutral)[c];
    value.stack = {{instance_id{1}, raw_prepare{}}, {instance_id{2}, wb},
                   {instance_id{3}, demosaic{}},
                   {instance_id{4}, default_exposure(true, true, false, image.facts.baseline_exposure)}};
  }
  else value.working = image.facts.working;
  return value;
}

exposure_facts camera_exposure(const decoded_image &image)
{
  return {image.facts.camera_bias, 0, image.facts.decoder == image_decoder::bayer};
}

pixel_rect photo_bounds(const edit &image, const decoded_image &original, const render_options &options)
{
  auto r = image.input == input_kind::bayer
    ? grid_map(original.facts.active, original.facts.exif_orientation).bounds()
    : original.rgb().bounds();
  for(const auto &item : image.stack)
  {
    if(const auto *s = std::get_if<crop>(&item.params); s && item.enabled && item.id != options.uncropped)
      r = grid_map(crop_area(r, *s), 1).bounds();
    if(item.id == options.through) break;
  }
  return options.grid == sample_grid{} ? r : grid_map(r, 1, options.grid).bounds();
}

static render_input _prepare(const prepared_stage &stage, const decoded_image &input, bool detail)
{
  const auto &image = *stage.image;
  if(input.source != image.source || input.facts.quality != decode_quality::full
     || (input.facts.decoder == image_decoder::bayer) != (image.input == input_kind::bayer))
    throw std::invalid_argument("wrong source or quality for edit");
  if(image.input == input_kind::rgb)
  {
    if(input.facts.working != image.working) throw std::invalid_argument("wrong working space");
    return {input.source, input.rgb()};
  }

  auto sensor = render_sensor(stage, input, detail);
  return {input.source, std::move(sensor.pixels), sensor.next_step, sensor.camera, std::move(sensor.detail)};
}

evaluated_image evaluate_photo(request_ptr request, const decoded_image &original,
                               std::size_t retained_limit)
{
  // decode each demanded source in its requested space once. a nested stage
  // never follows a filename or a catalog head after submission.
  const auto &closure = request->closure;
  using key = std::pair<source_id, dt_colorspaces_color_profile_type_t>;
  std::map<key, decoded_image> inputs;
  inputs.emplace(key{original.source, closure.root->working}, original);
  for(const auto &[id, image] : closure.resources.revisions)
  {
    const key binding{image->source, image->working};
    if(!inputs.contains(binding))
      inputs.emplace(binding, decode_source(*closure.resources.originals.at(image->source),
                                           decode_quality::full, image->working));
  }

  auto captured = std::make_shared<render_request>(*request);
  for(const auto &[binding, input] : inputs)
    captured->options.exposure.try_emplace(input.source, camera_exposure(input));
  auto plan = prepare_render(std::move(captured));
  std::map<revision_id, render_input> nested;
  std::map<source_id, raw_histogram> histograms;
  for(auto &stage : plan.stages)
  {
    const auto &image = *stage.image;
    const auto &decoded = inputs.at({image.source, image.working});
    if(stage.key.revision && !nested.contains(*stage.key.revision))
      nested.emplace(*stage.key.revision, _prepare(stage, decoded, false));
    // self-views and external overlays can demand different prefixes of
    // the same revision. share the measurement, resolve each use separately.
    for(auto &step : stage.steps)
      if(step.analysis == analysis_domain::full_raw)
      {
        if(!histograms.contains(image.source))
          histograms.emplace(image.source, analyze_raw(decoded));
        const auto &params = std::get<exposure>(image.stack[step.index].params);
        const auto ev = deflicker_ev(histograms.at(image.source), image.source, params);
        step.transform = resolve_exposure(params, camera_exposure(decoded), ev);
        if(!step.transform) throw std::invalid_argument("invalid measured exposure");
      }
  }
  auto root = _prepare(plan.stages.back(), original, request->options.detail);
  return evaluate_cpu(plan, root, nested, retained_limit);
}
}
