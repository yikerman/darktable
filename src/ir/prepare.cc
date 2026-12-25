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
static void
_exposure (prepared_step &step, const exposure &e, const edit &image,
           const render_options &options)
{
  const auto it = options.exposure.find (image.source);
  if (it == options.exposure.end () && image.input != input_kind::rgb
      && (e.compensate_bias || e.compensate_highlights))
    throw std::invalid_argument ("missing camera exposure facts");
  const auto facts
      = it == options.exposure.end () ? exposure_facts{} : it->second;
  if (e.deflicker)
    {
      if (!facts.raw_histogram)
        throw std::invalid_argument ("deflicker requires a raw histogram");
      step.analysis = analysis_domain::full_raw;
    }
  else
    {
      step.transform = resolve_exposure (e, facts);
      if (!step.transform)
        throw std::invalid_argument ("invalid manual exposure");
    }
}

static void
_dependencies (prepared_stage &stage, const stage_inputs &needed,
               const render_options &options, bool root)
{
  const auto &image = *stage.image;
  std::vector<mask_id> ordered;
  if (validate_order (image, &ordered) != order_error::none)
    throw std::invalid_argument ("invalid edit order");

  std::map<instance_id, std::size_t> position;
  for (const auto &item : image.stack)
    {
      const auto i = stage.steps.size ();
      position.emplace (item.id, i);
      const bool bypass
          = !stage.key.revision && options.unframed.contains (item.id);
      stage.steps.push_back ({ i,
                               item.enabled && !bypass,
                               needed.candidates.contains (item.id) && !bypass,
                               {},
                               {},
                               {} });
      if (item.id == stage.key.through)
        break;
    }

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
      step.guide_input |= part.reads (guide::input);
      step.guide_candidate |= part.reads (guide::candidate);
      step.candidate |= step.guide_candidate;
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

static void
_include (std::optional<pixel_rect> &window, pixel_rect sample)
{
  if (window
      && (sample.x < window->x || sample.y < window->y
          || sample.x + sample.width > window->x + window->width
          || sample.y + sample.height > window->y + window->height))
    window.reset ();
}

static void
_windows (prepared_stage &stage, const render_options &options, bool root)
{
  std::optional<pixel_rect> window;
  if (root)
    {
      window = options.region;
      for (const auto &m : options.measurements)
        if (!m.through)
          _include (window, m.region);
    }
  for (auto it = stage.steps.rbegin (); it != stage.steps.rend (); ++it)
    {
      for (auto index : it->measurements)
        _include (window, options.measurements[index].region);
      const auto &params = stage.image->stack[it->index].params;
      // geometry and sensor support depend on the decoded full frame
      if (it->candidate
          && (reframes (params) || std::holds_alternative<raw_prepare> (params)
              || std::holds_alternative<demosaic> (params)))
        window.reset ();
      it->input_window = window;
    }
}

prepared_render
prepare_render (request_ptr request)
{
  prepared_render plan{ std::move (request) };
  const auto &closure = plan.request->closure;
  const auto &options = plan.request->options;
  const sample_format rgb{ color_model::rgb,
                           options.format.role == channel_role::padding
                               ? channel_role::padding
                               : channel_role::alpha };
  constexpr sample_format raw{ color_model::none, channel_role::sensor };
  std::map<revision_stage, std::size_t> earlier;
  for (const auto &key : closure.order)
    {
      const bool root = key == closure.order.back ();
      prepared_stage stage{
        key, key.revision ? closure.resources.revisions.at (*key.revision)
                          : closure.root
      };
      const auto &image = *stage.image;
      const auto &needed = closure.inputs.at (key);
      if (image.working != DT_COLORSPACE_LIN_REC709
          && image.working != DT_COLORSPACE_LIN_REC2020)
        throw std::invalid_argument ("unsupported working profile");

      _dependencies (stage, needed, options, root);
      auto format = image.input != input_kind::rgb ? raw : rgb;
      white_balance effective;
      for (auto &step : stage.steps)
        {
          const auto &item = image.stack[step.index];
          step.input = step.operation = step.output = format;
          if (!step.candidate)
            continue;
          const auto &p = item.params;
          if (const auto *op = std::get_if<operation_values> (&p))
            {
              step.bound = bind_operation (*op);
              if (root && options.view && options.view->id == item.id)
                plan.view
                    = step.bound->spec->view->parse (options.view->fields);
            }
          if (auto *e = std::get_if<exposure> (&p))
            _exposure (step, *e, image, options);
          else if (std::holds_alternative<color_contrast> (p)
                   || (step.bound
                       && step.bound->spec->model == color_model::lab))
            {
              step.operation.model = color_model::lab;
              step.enter = color_conversion::rgb_to_lab;
              step.leave = color_conversion::lab_to_rgb;
            }
          else if (std::holds_alternative<demosaic> (p))
            step.output = format = rgb;
          else if (auto *balance = std::get_if<white_balance> (&p);
                   balance && step.apply)
            {
              if (item.coverage || item.opacity != 1
                  || item.mode != DEVELOP_BLEND_NORMAL2)
                throw std::invalid_argument ("white balance must be uniform");
              for (std::size_t c = 0; c < effective.gains.size (); ++c)
                effective.gains[c] *= balance->gains[c];
            }
          else if (auto *c = std::get_if<calibration> (&p);
                   c && !c->illuminant)
            step.followed_balance = effective;
          else if (auto *layer = std::get_if<overlay> (&p))
            {
              const revision_stage child{ layer->revision ? layer->revision
                                                          : key.revision,
                                          layer->through };
              step.secondary = earlier.at (child);
              plan.stages[*step.secondary].last_reader = plan.stages.size ();
            }
        }
      if (!root && format != rgb)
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
              if (format != rgb
                  || plan.request->delivery.model != color_model::cmyk)
                throw std::invalid_argument (
                    "ink requires CMYK delivery from RGB");
            }
          else if (output != format)
            throw std::invalid_argument ("incompatible stage output");
        }
      _windows (stage, options, root);
      earlier.emplace (key, plan.stages.size ());
      plan.stages.push_back (std::move (stage));
    }
  return plan;
}
}
