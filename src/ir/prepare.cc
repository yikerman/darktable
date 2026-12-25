/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/prepare.h"
#include "ir/edit_order.h"

#include <algorithm>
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

// the steps up to the requested stage, in their frames and formats
static void
_steps (prepared_stage &stage, const stage_inputs &needed,
        const render_options &options, sample_format rgb)
{
  const auto &image = *stage.image;
  const auto format = [&] (picture p)
    {
      return p == picture::rgb
                 ? rgb
                 : sample_format{ color_model::none, channel_role::sensor };
    };
  sensor_levels saturation{ 1, 1, 1, 1 };
  for (const auto &item : image.stack)
    {
      const bool bypass
          = !stage.key.revision && options.unframed.contains (item.id);
      const bool apply = item.enabled && !bypass;
      auto op = present (bind_operation (item.params));
      auto change
          = apply ? op.geometry (stage.frame) : unchanged (stage.frame.bounds);
      const auto to = next (change.bounds);
      const auto levels = apply ? op.saturation (saturation) : saturation;
      const auto &spec = *op.spec;
      stage.steps.push_back (
          { .index = stage.steps.size (),
            .apply = apply,
            .candidate = needed.candidates.contains (item.id) && !bypass,
            .op = std::move (op),
            .frame = stage.frame,
            .change = std::move (change),
            .saturation = saturation,
            .input = format (spec.reads),
            .output = format (spec.gives) });
      stage.frame.bounds = to;
      saturation = levels;
      if (item.id == stage.key.through)
        break;
    }
}

// which step computes, reads and releases each mask and measurement
static void
_dependencies (prepared_stage &stage, const stage_inputs &needed,
               const render_options &options, bool root)
{
  const auto &image = *stage.image;
  std::vector<mask_id> ordered;
  if (validate_order (image, &ordered) != order_error::none)
    throw std::invalid_argument ("invalid edit order");

  std::map<instance_id, std::size_t> position;
  for (const auto &step : stage.steps)
    position.emplace (image.stack[step.index].id, step.index);
  std::map<mask_id, std::size_t> last;
  for (auto id : ordered)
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
      step.candidate |= part.reads (guide::candidate);
      stage.detail |= part.refine.details != 0;
      if (auto *group = std::get_if<mask_group> (&part.value))
        for (const auto &member : *group)
          if (member.enabled)
            last.at (member.child) = std::max (last.at (member.child), i);
    }
  if (root)
    for (std::size_t i = 0; i < options.measurements.size (); ++i)
      if (auto id = options.measurements[i].through)
        stage.steps[position.at (*id)].measurements.push_back (i);

  for (auto &step : stage.steps)
    {
      const auto id = image.stack[step.index].coverage;
      if (step.apply && id)
        last.at (*id) = std::max (last.at (*id), step.index);
    }
  for (auto [id, i] : last)
    if (!root || id != options.plane)
      stage.steps[i].release.push_back (id);
  std::erase_if (stage.steps,
                 [] (const prepared_step &step)
                   {
                     return !step.candidate && step.produce.empty ()
                            && step.measurements.empty ();
                   });
}

prepared_render
prepare_render (request_ptr request,
                const std::function<operation_frame (const edit &)> &original)
{
  prepared_render plan{ std::move (request) };
  const auto &closure = plan.request->closure;
  const auto &options = plan.request->options;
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
      if (image.working != DT_COLORSPACE_LIN_REC709
          && image.working != DT_COLORSPACE_LIN_REC2020)
        throw std::invalid_argument ("unsupported working profile");

      stage.frame = original (image);
      stage.detail = root && options.detail;
      _steps (stage, needed, options, rgb);
      const auto last
          = stage.steps.empty ()
                ? (image.input == input_kind::rgb ? rgb : sample_format{})
                : stage.steps.back ().output;
      _dependencies (stage, needed, options, root);
      for (auto &step : stage.steps)
        {
          if (!step.candidate)
            continue;
          const auto &item = image.stack[step.index];
          if (root && options.view && options.view->id == item.id)
            plan.view = step.op.spec->view->parse (options.view->fields);
          if (const auto *layer = layer_of (item.params))
            {
              step.layer = earlier.at (
                  { layer->revision ? layer->revision : key.revision,
                    layer->through });
              plan.stages[*step.layer].last_reader = plan.stages.size ();
            }
        }
      if (!root && last != rgb)
        throw std::invalid_argument ("overlay requires a working RGB stage");
      if (root)
        {
          const auto output = options.format;
          if (output.role == channel_role::coverage)
            {
              if (!options.plane)
                throw std::invalid_argument ("coverage requires a mask");
            }
          else if (output.model == color_model::cmyk)
            {
              if (last != rgb
                  || plan.request->delivery.model != color_model::cmyk)
                throw std::invalid_argument (
                    "ink requires CMYK delivery from RGB");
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
