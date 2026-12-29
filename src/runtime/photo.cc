/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/photo.h"
#include "codecs/input.h"
#include "kernels/sensor_codes.h"
#include "runtime/camera_profile.h"

#include <algorithm>
#include <ranges>
#include <stdexcept>

namespace dt
{
input_color
initial_color (const input_traits &input)
{
  // store the fallback explicitly. older matrixless edits with no
  // assignment treat the sensor samples as already in the working space
  return input.color == sensor_color::unknown
                 && assignable (DT_COLORSPACE_LIN_REC709, input)
             ? input_color{ DT_COLORSPACE_LIN_REC709 }
             : input_color{};
}

bool
has_dng_look (const input_facts &facts)
{
  return facts.dng && facts.dng->profile
         && std::ranges::any_of (
             facts.dng->profile->lights, [] (const auto &light)
               { return light.forward || !light.map.empty (); });
}

bool
input_profile_fits (const valid_edit &image, const input_facts &facts,
                    const std::map<asset_id, pinned_asset> &assets,
                    bool legacy_look)
{
  const auto &input = image->color;
  if (input.profile == DT_COLORSPACE_NONE)
    return true;
  if (facts.samples == color_model::lab
      || (facts.samples == color_model::cmyk && !input.icc))
    return false;
  if (facts.raw ())
    {
      if (!supports_input (*image, facts)
          || (input.profile == DT_COLORSPACE_DNG_LOOK && !legacy_look
              && !has_dng_look (facts)))
        return false;
      // a profile can be valid on its own and still fail to balance this
      // sensor
      const operation_frame frame{ tag<space::input> (facts.full), 1, &facts };
      camera_profile (facts, input, assets, image->working,
                      camera_levels (image, frame));
    }
  else if (input.icc)
    check_input_profile (assets.at (*input.icc), facts);
  return true;
}

valid_edit
initial_edit (const decoded_image &image)
{
  edit value{};
  value.source = image.source;
  value.input = image.facts.traits ();
  value.color = initial_color (value.input);
  if (value.input.kind == input_kind::rgb)
    value.working = image.facts.working;
  const auto all = operations ();
  std::vector<const operation_spec *> ordered (all.begin (), all.end ());
  std::ranges::stable_sort (ordered, {}, &operation_spec::order);
  for (const auto *spec : ordered)
    if (const auto settings
        = spec->initial ? spec->initial (image.facts) : std::nullopt)
      value.stack.push_back (
          { instance_id{ std::int64_t (value.stack.size () + 1) },
            { spec->name, spec->write (settings->params) },
            settings->enabled });
  // the settings follow what the file says of itself
  return checked (validate_order (std::move (value)));
}

decoded_image
decode_original (const edit &image, const revision_resources &available,
                 const decode_admission &admit)
{
  const decode_binding needed (image);
  assigned_profile assigned{ needed.profile };
  if (needed.icc)
    assigned.icc = available.assets.at (*needed.icc);
  return decode_source (present (available.originals.at (image.source)),
                        decode_quality::full, { image.working, assigned },
                        admit);
}

operation_frame
original_frame (const decoded_image &original)
{
  return std::visit (
      [&] (const auto &pixels) -> operation_frame
        {
          return { tag<space::input> (pixels.bounds ()), pixels.grid ().scale,
                   &original.facts };
        },
      original.pixels);
}

operation_frame
photo_frame (const decoded_image &original)
{
  auto frame = original_frame (original);
  if (original.facts.raw ())
    frame.bounds
        = next (original.facts.sensor_geometry (original.facts.active).bounds);
  return frame;
}

static control_projection
_projection (const edit &image, operation_frame frame,
             const render_options &options,
             std::optional<instance_id> from = {},
             std::optional<instance_id> until = {})
{
  if (image.input.kind != input_kind::rgb)
    frame.bounds = tag<space::input> (frame.facts->full);
  control_projection path{ frame.bounds, unchanged (frame.bounds) };
  auto bounds = frame.bounds;
  const auto last
      = std::ranges::find_if (
            image.stack | std::views::reverse, [] (const instance &item)
              { return item.enabled && operation (item.params.name).project; })
            .base ();
  std::optional<frame_change> after;
  const auto append = [&] (frame_change change)
    {
      if (after)
        after = *after | change;
      frame.bounds = next (change.bounds);
    };
  const auto resize = [&]
    {
      if (options.grid != sample_grid{ frame.scale })
        {
          if (options.purpose == render_purpose::export_file)
            {
              frame.native = frame.bounds;
              frame.native_offset
                  = { options.grid.offset_x, options.grid.offset_y };
            }
          append (grid_map (frame.bounds, 1, options.grid));
          frame.scale = options.grid.scale;
        }
    };
  const auto first = resize_start (image, options);
  std::size_t i = 0;
  for (const auto &item : image.stack)
    {
      if (i++ == first)
        resize ();
      if (item.id == until)
        return path;
      if (item.id == from)
        {
          bounds = frame.bounds;
          after = unchanged (frame.bounds);
        }
      if (item.enabled && !options.unframed.contains (item.id)
          && operation (item.params.name).geometry)
        {
          auto op = present (bind_operation (item.params));
          if (op.spec->project)
            op.settings = op.spec->project (op.settings, path);
          frame.uncropped = options.uncropped == item.id;
          const auto change = op.geometry (frame);
          const bool project = until || image.stack.begin () + i < last;
          const bool resample = frame.native && !op.spec->fixed_bounds;
          if (project || resample)
            {
              const auto &full
                  = frame.native
                        ? op.geometry ({ tag<space::input> (*frame.native), 1,
                                         frame.facts })
                        : change;
              if (project)
                path.input = std::move (path.input) | full;
              if (resample)
                {
                  const auto offset = frame.native_offset;
                  const grid_map input (*frame.native, 1,
                                        { frame.scale, offset.x, offset.y });
                  const auto map = grid_after (input, full, change);
                  frame.native = map.area;
                  frame.native_offset
                      = { map.grid.offset_x, map.grid.offset_y };
                }
            }
          append (change);
        }
      if (item.id == options.through)
        break;
    }
  if (i <= first)
    resize ();
  return { bounds, std::move (after).value_or (unchanged (frame.bounds)) };
}

control_projection
controls_before (const edit &image, instance_id id, operation_frame original)
{
  return _projection (image, original, {}, {}, id);
}

pixel_rect
photo_bounds (const edit &image, const decoded_image &original,
              const render_options &options)
{
  return _projection (image, original_frame (original), options).input.bounds;
}

edit_projection::edit_projection (const edit &image, instance_id instance,
                                  operation_frame frame,
                                  const render_options &options)
{
  auto path = _projection (image, frame, options, instance);
  bounds = path.original;
  const auto last = next (path.input.bounds);
  map = std::move (path.input) | unchanged<space::shown> (last);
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

// the codes of a mosaic become numbers only where they are read. a complete
// plane of them would double the memory of the original
static image_buffer
_window (const decoded_image &input, pixel_rect window)
{
  if (!input.integer_mosaic ())
    return std::get<image_buffer> (input.pixels).crop (window);
  const auto codes = input.raw ().crop (window);
  return on_host (
      [&] (device_chain &chain)
        {
          return invoke_image (chain, window, codes.format (), codes.grid (),
                               kernels::sensor_codes, codes);
        });
}

render_input
prepare_input (const prepared_stage &stage, const decoded_image &input,
               std::vector<pixel_rect> windows)
{
  if (const auto &kept = stage.retained)
    return { windows.empty () ? kept->pixels
                              : kept->pixels.crop (windows[kept->step]),
             kept->step, std::move (windows) };
  const auto window
      = windows.empty () ? original_frame (input).bounds : windows.front ();
  return { _window (input, window), 0, std::move (windows) };
}

const decoded_image &
prepared_photo::source (const prepared_stage &stage) const
{
  return *inputs.at (decode_binding (*stage.image));
}

// retain the measured sensor prefix and any masks that are still live
// so the remaining steps can process small windows
static void
_retain (prepared_render &plan, prepared_stage &stage,
         const decoded_image &input, const decode_admission &admit,
         const decode_admission &scratch)
{
  const auto resolver = [] (const prepared_step &step)
    { return resolver_for (step.op.spec->name); };
  std::size_t end = 0; // after the last such step
  for (std::size_t i = 0; i < stage.steps.size (); ++i)
    {
      const auto &step = stage.steps[i];
      if (step.input.model != color_model::none)
        break;
      if (!step.candidate)
        continue;
      if (step.measures_input () && step.output.model == color_model::none)
        end = i + 1;
      else if (step.needs_everything ()
               && (step.output.model == color_model::none || resolver (step)))
        end = i + 1;
    }
  if (!end)
    return;

  std::size_t count = 0, extra = 0, planes = 0, tables = 0;
  bool blur = false, blend = false;
  for (std::size_t i = 0; i < end; ++i)
    {
      const auto &step = stage.steps[i];
      const auto &r = step.frame.bounds;
      const auto pixels = std::size_t (r.width) * r.height;
      count = std::max (count, pixels);
      const auto &item = stage.image->stack[step.index];
      blend |= step.apply && item.blend_enabled && item.has_blend ();
      planes += step.produce.size () + step.publish_mask;
      for (auto id : step.produce)
        {
          const auto &part = stage.image->masks.at (id);
          blur |= part.refine.blur > 0;
          if (const auto *group = std::get_if<mask_group> (&part.value))
            blur |= std::ranges::any_of (group->members,
                                         [] (const mask_member &m)
                                           { return m.refine.blur > 0; });
          if (const auto *s = std::get_if<stroke> (&part.value))
            tables += 5 * sizeof (float) * stroke_vertices (*s, r);
        }
      // the last one only measures its input if it can
      if (i + 1 < end || !resolver (step))
        extra = std::max (extra, step.op.scratch (pixels, step.frame));
    }
  if (admit)
    admit (count * sizeof (float));
  // source and candidate, plus blend, mask intermediates and blur scans
  const auto lanes = 2 + planes + 2 * blend + (planes ? 3 : 0) + 10 * blur;
  if (tables > SIZE_MAX - extra
      || count > (SIZE_MAX - extra - tables) / lanes / sizeof (float))
    throw std::bad_alloc ();
  if (scratch)
    scratch (extra + tables + lanes * count * sizeof (float));

  retain_sensor (plan, stage, _window (input, original_frame (input).bounds),
                 end);
  if (admit)
    {
      for (const auto &[id, mask] : stage.retained->masks)
        admit (mask.raw ()->number_of_elements () * sizeof (float));
      for (const auto &[id, plane] : stage.retained->planes)
        if (plane)
          admit (plane->raw ()->number_of_elements () * sizeof (float));
    }
}

static std::shared_ptr<const camera_profile>
_camera (const prepared_stage &stage, const input_facts &facts,
         const std::map<asset_id, pinned_asset> &assets)
{
  const auto rgb = std::ranges::find_if (
      stage.steps, [] (const prepared_step &step)
        { return step.output.model == color_model::rgb; });
  // a mosaic needs a profile only when it becomes photographic RGB
  if (rgb == stage.steps.end () || rgb->frame.monitor_codes)
    return {};
  return std::make_shared<const camera_profile> (facts, stage.image->color,
                                                 assets, stage.image->working,
                                                 stage.sensor_gains);
}

prepared_photo
prepare_photo (request_ptr request, const decoded_image &original,
               const decode_admission &admit, const decode_admission &analysis,
               std::stop_token stop, bool before)
{
  // decode each demanded source in its requested space once. a nested stage
  // never follows a filename or a catalog head after submission.
  const auto &closure = request->closure;
  using key = decode_binding;
  prepared_photo photo;
  auto &inputs = photo.inputs;
  if (!matches (*closure.root, original))
    throw std::invalid_argument ("the original was not decoded for the edit");
  inputs.emplace (key (*closure.root),
                  std::make_shared<const decoded_image> (original));
  for (const auto &[id, image] : closure.resources.revisions)
    {
      const key binding (*image);
      if (!inputs.contains (binding))
        inputs.emplace (
            binding, std::make_shared<const decoded_image> (
                         decode_original (*image, closure.resources, admit)));
    }

  photo.plan = prepare_render (
      std::move (request),
      [&] (const edit &image)
        {
          const auto &input = *inputs.at (key (image));
          if (!matches (image, input))
            throw std::invalid_argument ("the original of a layer changed");
          return original_frame (input);
        },
      before);
  photo.plan.stop = stop;
  std::map<source_id,
           std::pair<sensor_readout, std::shared_ptr<const raw_histogram>>>
      histograms;
  for (auto &stage : photo.plan.stages)
    {
      const auto &decoded = photo.source (stage);
      const auto meter = [] (const prepared_step &step)
        { return step.candidate && step.op.histogram (); };
      if (auto first = std::ranges::find_if (stage.steps, meter);
          first != stage.steps.end ())
        {
          const auto selected = read_sensor (stage.image, decoded.facts);
          auto &[previous, histogram] = histograms[decoded.source];
          if (!histogram || selected != previous)
            {
              // histogram_raw keeps a 65536-bin partial per 64-row stripe on
              // CPU
              constexpr auto bins = 65536 * sizeof (std::uint32_t);
              if (admit)
                admit (bins);
              if (analysis)
                analysis (((std::size_t (selected.active.height) + 63) / 64)
                          * bins);
              histogram = std::make_shared<const raw_histogram> (
                  analyze_raw (decoded, selected));
              previous = selected;
            }
          stage.histogram = histogram;
          // the measured gain also changes where later steps clip
          auto levels = first->saturation;
          for (auto &step : std::ranges::subrange (first, stage.steps.end ()))
            {
              step.saturation = levels;
              if (meter (step))
                {
                  const auto resolve = resolver_for (step.op.spec->name);
                  step.op.settings
                      = resolve ({}, step.op.settings,
                                 context_of (photo.plan, stage, step,
                                             step.change.bounds));
                }
              if (step.apply)
                levels = step.op.saturation (step.frame, levels);
            }
        }
      if (decoded.facts.raw ()
          && stage.image->color.profile != DT_COLORSPACE_NONE)
        stage.camera
            = _camera (stage, decoded.facts, closure.resources.assets);
      for (auto &step : stage.steps)
        if (step.candidate && step.input.model == color_model::rgb
            && !step.op.spec->histogram && !step.op.spec->analysis)
          if (const auto resolve = resolver_for (step.op.spec->name))
            {
              check_canceled (stop);
              auto context
                  = context_of (photo.plan, stage, step, step.change.bounds);
              context.retain = admit;
              context.scratch = analysis;
              step.op.settings = resolve ({}, step.op.settings, context);
            }
      _retain (photo.plan, stage, decoded, admit, analysis);
    }
  return photo;
}

device_result<evaluated_image>
evaluate_photo (const prepared_photo &photo, const memory_budget &budget,
                const guide_lookup *guides)
{
  return evaluate (
      photo.plan,
      [&] (const prepared_stage &stage)
        {
          auto input = prepare_input (stage, photo.source (stage));
          if (&stage == &photo.plan.stages.back ())
            input.guides = guides;
          return input;
        },
      photo.plan.request->options.region, budget);
}

evaluated_image
evaluate_photo (request_ptr request, const decoded_image &original)
{
  return evaluate_photo (prepare_photo (std::move (request), original)).pixels;
}
}
