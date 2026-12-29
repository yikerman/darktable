/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/prepare.h"
#include "ir/sensor_prefix.h"

#include <algorithm>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace dt
{
bool
prepared_step::needs_everything () const
{
  const auto &to = change.bounds;
  return op.needs (frame, { to.x, to.y, 1, 1 }) == frame.bounds;
}

std::size_t
output_start (const edit &image, const render_options &options)
{
  auto first = image.stack.size ();
  for (auto i = first; i > 0; --i)
    {
      const auto &item = image.stack[i - 1];
      if (operation (item.params.name).output_effect)
        first = i - 1;
      else if (item.enabled && !options.unframed.contains (item.id))
        break;
    }
  return first;
}

std::size_t
resize_start (const edit &image, const render_options &options)
{
  return options.resize_early ? sensor_end (image)
                              : output_start (image, options);
}

sensor_readout
read_sensor (const valid_edit &image, const input_facts &facts)
{
  const auto &codes = image.operations ().front ();
  return codes.spec->readout (codes.settings, facts);
}

bool
monochrome_sensor (const valid_edit &image)
{
  if (image->input.kind == input_kind::monochrome)
    return true;
  for (const auto &op : image.operations ())
    {
      if (op.spec->monochrome)
        return op.spec->monochrome (op.settings);
      if (op.spec->formats (image->input.kind).gives == picture::rgb)
        break;
    }
  return false;
}

// the steps up to the requested stage, in their frames and formats
static void
_steps (prepared_stage &stage, const stage_inputs &needed,
        const render_options &options, sample_format rgb,
        const typed_settings *view = nullptr)
{
  const auto &stack = stage.image->stack;
  stage.frame.monochrome = monochrome_sensor (stage.image);
  const auto format = [&] (picture p)
    {
      if (p == picture::codes
          && stage.image->input.kind == input_kind::linear_raw)
        return sample_format{ color_model::rgb, channel_role::alpha };
      return p == picture::rgb
                 ? rgb
                 : sample_format{ color_model::none, channel_role::sensor };
    };
  control_projection path{ stage.frame.bounds,
                           unchanged (stage.frame.bounds) };
  const auto operations = stage.image.operations ();
  const auto last
      = std::ranges::find_if (operations | std::views::reverse,
                              [] (const bound_operation &op)
                                { return bool (op.spec->project); })
            .base ();
  sensor_levels saturation{ 1, 1, 1, 1 };
  for (std::size_t i = 0; i < stack.size (); ++i)
    {
      const auto &item = stack[i];
      const bool bypass
          = !stage.key.revision && options.unframed.contains (item.id);
      const bool candidate = needed.candidates.contains (item.id) && !bypass;
      const bool apply = item.enabled && !bypass
                         && !stage.key.excluded.contains (item.params.name)
                         && (!options.view || candidate);
      auto op = operations[i];
      if (op.spec->project)
        op.settings = op.spec->project (op.settings, path);
      stage.frame.uncropped
          = !stage.key.revision && options.uncropped == item.id;
      auto change
          = apply ? op.geometry (stage.frame) : unchanged (stage.frame.bounds);
      if (operations.begin () + i + 1 < last && apply && op.spec->geometry)
        path.input = std::move (path.input) | change;
      const auto to = next (change.bounds);
      const auto levels
          = apply ? op.saturation (stage.frame, saturation) : saturation;
      const auto formats = op.spec->formats (stage.image->input.kind);
      if (formats.reads == picture::codes)
        stage.sensor_gains = levels;
      stage.steps.push_back ({ .index = i,
                               .apply = apply,
                               .candidate = candidate,
                               .op = op,
                               .frame = stage.frame,
                               .change = std::move (change),
                               .saturation = saturation,
                               .input = format (formats.reads),
                               .output = format (formats.gives) });
      if (candidate && view && options.view->id == item.id)
        {
          stage.steps.back ().frame.view = view;
          stage.frame.monitor_codes = options.view->monitor_codes;
        }
      stage.frame.bounds = to;
      saturation = levels;
      if (item.id == stage.key.through)
        break;
    }
}

sensor_levels
camera_levels (const valid_edit &image, operation_frame original)
{
  const auto operations = image.operations ();
  const auto rgb = std::ranges::find_if (
      operations,
      [&] (const bound_operation &op)
        {
          return op.spec->formats (image->input.kind).gives == picture::rgb;
        });
  prepared_stage stage{ { {}, image->stack[rgb - operations.begin ()].id },
                        image,
                        original };
  _steps (stage, {}, {}, { color_model::rgb, channel_role::alpha });
  return stage.sensor_gains;
}

// which step computes, reads and releases each mask and measurement
static void
_dependencies (prepared_stage &stage, const stage_inputs &needed,
               const render_options &options, bool root, bool before)
{
  const auto &image = *stage.image;
  std::map<instance_id, std::size_t> position;
  for (const auto &step : stage.steps)
    position.emplace (image.stack[step.index].id, step.index);
  std::map<mask_id, std::size_t> last;
  for (auto id : stage.image.masks ())
    {
      if (!needed.masks.contains (id))
        continue;
      const auto &part = image.masks.at (id);
      const auto i = position.at (part.producer);
      auto &step = stage.steps[i];
      step.produce.push_back (id);
      last[id] = i;
      if (!part.enabled)
        continue;
      if (step.apply && std::holds_alternative<operation_raster> (part.value))
        step.frame.raster = true;
      stage.detail |= part.refine.details != 0;
      if (auto *group = std::get_if<mask_group> (&part.value))
        for (const auto &member : group->members)
          if (member.enabled)
            {
              stage.detail |= member.refine.details != 0;
              last.at (member.child) = std::max (last.at (member.child), i);
            }
    }
  if (root)
    for (std::size_t i = 0; i < options.measurements.size (); ++i)
      if (auto id = options.measurements[i].through)
        stage.steps[position.at (*id)].measurements.push_back (i);

  for (auto &step : stage.steps)
    {
      const auto &item = image.stack[step.index];
      step.suppress_mask = needed.suppress_mask == item.id;
      const auto id = step.suppress_mask ? std::nullopt : item.coverage;
      step.publish_mask = root && options.all_masks && step.apply
                          && (step.frame.raster
                              || (item.blend_enabled && item.has_blend ()));
      if (step.apply && item.blend_enabled && id && !step.frame.view)
        last.at (*id) = std::max (last.at (*id), step.index);
    }
  for (auto [id, i] : last)
    if (!root || id != options.plane)
      stage.steps[i].release.push_back (id);
  std::erase_if (stage.steps,
                 [&] (const prepared_step &step)
                   {
                     const bool inspect = root && options.channel
                                          && options.channel->id
                                                 == image.stack[step.index].id;
                     return !(before
                              && step.index == position.at (*options.through))
                            && !inspect && !step.candidate
                            && step.produce.empty ()
                            && step.measurements.empty ();
                   });
}

grid_map
grid_after (const grid_map &input, const frame_change &native,
            const frame_change &sampled)
{
  // a rounded crop or flip can shift the sampled origin within its native
  // frame
  const auto p = input.reverse (sampled.reverse ({ -.5, -.5 }));
  const auto q = native.forward (tag<space::input> (p));
  return { native.bounds,
           1,
           { input.grid.scale, q.x + .5 - native.bounds.x,
             q.y + .5 - native.bounds.y } };
}

static void
_output (prepared_stage &stage, const render_options &options)
{
  const auto &image = *stage.image;
  const auto first = output_start (image, options);
  const auto effect = std::ranges::find_if (
      stage.steps,
      [&] (const prepared_step &step)
        {
          const auto &probe = options.channel;
          return step.index >= first && step.op.spec->output_effect
                 && (step.candidate || !step.produce.empty ()
                     || (probe && probe->id == image.stack[step.index].id));
        });
  if (effect != stage.steps.end () && !effect->frame.monitor_codes)
    stage.output = effect - stage.steps.begin ();
  const auto from = options.resize_early
                        ? std::ranges::lower_bound (
                              stage.steps, resize_start (image, options), {},
                              &prepared_step::index)
                        : effect;
  if (from == stage.steps.end ()
      || options.grid == sample_grid{ from->frame.scale })
    return;
  auto &resize
      = stage.resize.emplace (std::size_t (from - stage.steps.begin ()),
                              grid_map (from->frame.bounds, 1, options.grid));
  stage.frame.bounds = tag<space::input> (resize.map.bounds ());
  stage.frame.scale = options.grid.scale;
  auto map = resize.map;
  for (auto &step : std::ranges::subrange (from, stage.steps.end ()))
    {
      const auto native = std::move (step.change);
      if (options.purpose == render_purpose::export_file)
        {
          step.frame.native = map.area;
          step.frame.native_offset = { map.grid.offset_x, map.grid.offset_y };
        }
      step.frame.bounds = stage.frame.bounds;
      step.frame.scale = stage.frame.scale;
      step.change = step.apply ? step.op.geometry (step.frame)
                               : unchanged (step.frame.bounds);
      stage.frame.bounds = next (step.change.bounds);
      if (step.apply && !step.op.spec->fixed_bounds)
        map = grid_after (map, native, step.change);
      if (std::ranges::any_of (step.produce,
                               [&] (mask_id id)
                                 {
                                   return std::holds_alternative<asset_id> (
                                       image.masks.at (id).value);
                                 }))
        step.raster_grid = map;
    }
}

prepared_render
prepare_render (request_ptr request,
                const std::function<operation_frame (const edit &)> &original,
                bool before)
{
  prepared_render plan{ std::move (request) };
  const auto &closure = plan.request->closure;
  const auto &options = plan.request->options;
  if (before && !options.through)
    throw std::invalid_argument ("missing input stage");
  const sample_format rgb{ color_model::rgb,
                           options.format.role == channel_role::padding
                               ? channel_role::padding
                               : channel_role::alpha };
  std::map<revision_stage, std::size_t> earlier;
  for (const auto &key : closure.order)
    {
      const bool root = key == closure.order.back ();
      prepared_stage stage{ key,
                            key.revision ? closure.resources.revisions.at (
                                               *key.revision)
                                         : closure.root,
                            {} };
      const auto &image = *stage.image;
      const auto &needed = closure.inputs.at (key);
      stage.frame = original (image);
      stage.detail = root && options.detail;
      if (root)
        stage.frame.render = &options;
      _steps (stage, needed, options, rgb,
              root && plan.request->view ? &*plan.request->view : nullptr);
      const auto last
          = stage.steps.empty ()
                ? (image.input.kind == input_kind::rgb ? rgb : sample_format{})
                : stage.steps.back ().output;
      _dependencies (stage, needed, options, root, root && before);
      if (root && before)
        {
          plan.probe = std::move (stage.steps.back ());
          stage.steps.pop_back ();
          stage.frame = plan.probe->frame;
        }
      for (auto &step : stage.steps)
        {
          if (!step.candidate)
            continue;
          const auto &item = image.stack[step.index];
          if (root && step.apply && options.purpose == render_purpose::preview
              && options.quality == render_quality::full
              && options.readings.contains (item.id))
            step.reading = step.op.spec->reading;
          if (auto it = needed.layers.find (item.id);
              it != needed.layers.end ())
            {
              step.layer = earlier.at (it->second);
              step.frame.layer_bounds = plan.stages[*step.layer].frame.bounds;
              plan.stages[*step.layer].last_reader = plan.stages.size ();
            }
        }
      if (!root && last != rgb)
        throw std::invalid_argument ("overlay requires a working RGB stage");
      if (root)
        {
          _output (stage, options);
          const auto output = options.format;
          if (output.role == channel_role::coverage)
            {
              if (!options.plane)
                throw std::invalid_argument ("coverage requires a mask");
            }
          else if (output.model == color_model::cmyk
                   || output.model == color_model::xyz)
            {
              if (last != rgb || plan.request->delivery.model != output.model)
                throw std::invalid_argument (
                    "delivery requires matching channels from RGB");
            }
          else if (output != last)
            throw std::invalid_argument ("incompatible stage output");
        }
      earlier.emplace (key, plan.stages.size ());
      plan.stages.push_back (std::move (stage));
    }
  return plan;
}
}
