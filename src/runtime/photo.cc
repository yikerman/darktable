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

struct frame_projection
{
  struct step
  {
    std::size_t index;
    bool grid;
    frame_change map;
  };

  std::vector<memory_budget::claim> storage{};
  std::vector<step> steps{};
  std::size_t end{};
  input_area original{};

  input_area
  bounds (std::size_t first) const
  {
    return first ? next (steps[first - 1].map.bounds) : original;
  }
};

static control_projection
_projection (const edit &image, operation_frame frame,
             const render_options &options,
             std::optional<instance_id> from = {},
             std::optional<instance_id> until = {},
             frame_projection *record = nullptr,
             std::span<const bound_operation> operations = {})
{
  if (image.input.kind != input_kind::rgb)
    frame.bounds = tag<space::input> (frame.facts->full);
  if (record)
    record->original = frame.bounds;
  control_projection path{ frame.bounds, unchanged (frame.bounds) };
  auto bounds = frame.bounds;
  const auto last
      = std::ranges::find_if (
            image.stack | std::views::reverse, [] (const instance &item)
              { return item.enabled && operation (item.params.name).project; })
            .base ();
  std::optional<frame_change> after;
  std::size_t i = 0;
  const auto append = [&] (frame_change change, bool grid = false)
    {
      frame.bounds = next (change.bounds);
      if (after)
        after = std::move (*after) | std::move (change);
      else if (record)
        record->steps.push_back ({ i, grid, std::move (change) });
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
          append (grid_map (frame.bounds, 1, options.grid), true);
          frame.scale = options.grid.scale;
        }
    };
  const auto first = resize_start (image, options);
  for (const auto &item : image.stack)
    {
      if (i == first)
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
          auto op = record ? operations[i]
                           : present (bind_operation (item.params));
          if (op.spec->project)
            op.settings = op.spec->project (op.settings, path);
          frame.uncropped = options.uncropped == item.id;
          auto change = op.geometry (frame);
          const bool project = until || image.stack.begin () + i + 1 < last;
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
          append (std::move (change));
        }
      ++i;
      if (item.id == options.through)
        break;
    }
  if (i <= first)
    resize ();
  return { bounds, std::move (after).value_or (unchanged (frame.bounds)) };
}

std::shared_ptr<const frame_projection>
prepare_projection (
    const render_request &request, const decoded_image &original,
    const std::function<memory_budget::claim (std::size_t)> &reserve)
{
  const auto &root = request.closure.root;
  const auto operations = root.operations ();
  const auto &options = request.options;
  auto frame = original_frame (original);
  std::size_t count = options.grid != sample_grid{ frame.scale };
  std::size_t end = 0;
  for (auto &&[item, op] : std::views::zip (root->stack, operations))
    {
      ++end;
      if (item.enabled && op.spec->geometry
          && !options.unframed.contains (item.id))
        ++count;
      if (item.id == options.through)
        break;
    }
  auto storage = reserve (sizeof (frame_projection)
                          + count * sizeof (frame_projection::step));
  auto path = std::make_shared<frame_projection> ();
  path->storage.push_back (std::move (storage));
  // a trailing insertion is visible only for the complete stack
  path->end = end + !options.through;
  path->steps.reserve (count);
  const decode_admission admit
      = [&] (std::size_t bytes) { path->storage.push_back (reserve (bytes)); };
  frame.retain_geometry = &admit;
  _projection (*root, frame, options, {}, {}, path.get (), operations);
  return path;
}

namespace
{
struct slot
{
  std::size_t input, output;
};

std::optional<std::size_t>
_position (const valid_edit &root, instance_id id, const instance *absent)
{
  const auto &stack = root->stack;
  const auto found = std::ranges::find (stack, id, &instance::id);
  if (found != stack.end ())
    return found - stack.begin ();
  return absent ? control_position (root, *absent) : std::nullopt;
}

std::optional<slot>
_locate (const frame_projection &path, const render_request &request,
         instance_id id, const instance *absent)
{
  const auto &root = request.closure.root;
  const auto at = _position (root, id, absent);
  if (!at || *at >= path.end)
    return {};
  const auto &steps = path.steps;
  auto first = std::ranges::lower_bound (steps, *at, {},
                                         &frame_projection::step::index);
  const bool stored = *at < root->stack.size () && root->stack[*at].id == id;
  // an ordinary control inserted before an output effect is still native.
  // the existing effect itself reads the resized picture
  if (first != steps.end () && first->index == *at && first->grid
      && (stored || request.options.resize_early
          || operation (absent->params.name).output_effect))
    ++first;
  const std::size_t input = first - steps.begin ();
  const bool applies = stored && first != steps.end () && first->index == *at;
  return slot{ input, input + applies };
}

template <coordinate_space To>
transform<space::input, To>
_maps (const std::shared_ptr<const frame_projection> &path, std::size_t first,
       std::size_t end)
{
  const auto range = [path, first, end]
    { return std::span (path->steps).subspan (first, end - first); };
  return { tag<To> (path->bounds (end)),
           [range] (point_in<space::input> p)
             {
               for (const auto &step : range ())
                 p = next (step.map.forward (p));
               return tag<To> (p);
             },
           [range] (point_in<To> p)
             {
               auto q = tag<space::input> (p);
               for (const auto &step : range () | std::views::reverse)
                 q = step.map.reverse (tag<space::output> (q));
               return q;
             } };
}

}

bool
same_control_input (const valid_edit &shown, const valid_edit &live,
                    const instance &item, const render_options &options)
{
  if (shown == live && options.unframed.empty () && !options.uncropped)
    return true;
  const auto before = _position (shown, item.id, &item);
  const auto now = _position (live, item.id, &item);
  if (!before || !now || shown->source != live->source)
    return false;
  // only the ordered changes of frame before this control affect its input
  const auto geometry = [] (const instance &step)
    { return step.enabled && operation (step.params.name).geometry; };
  auto displayed
      = std::span (shown->stack).first (*before)
        | std::views::filter (
            [&] (const instance &step)
              {
                return geometry (step) && !options.unframed.contains (step.id);
              });
  auto current
      = std::span (live->stack).first (*now) | std::views::filter (geometry);
  return std::ranges::equal (
      displayed, current, [&] (const instance &a, const instance &b)
        { return options.uncropped != a.id && a.params == b.params; });
}

std::optional<edit_projection>
project_instance (const std::shared_ptr<const frame_projection> &path,
                  const render_request &request, instance_id id,
                  const instance *absent)
{
  if (path)
    if (const auto position = _locate (*path, request, id, absent))
      return edit_projection (path, position->input);
  return {};
}

std::optional<warp_projection>
project_warp (const std::shared_ptr<const frame_projection> &path,
              const render_request &request, const valid_edit &live,
              const instance &item)
{
  if (!path)
    return {};
  const auto at = _locate (*path, request, item.id, &item);
  if (!at)
    return {};
  const auto after = std::span (path->steps).subspan (at->output);
  const auto scale = std::ranges::any_of (after, &frame_projection::step::grid)
                         ? request.options.grid.scale
                         : 1.;
  return warp_projection{
    { path->original, _maps<space::output> (path, 0, at->input) },
    edit_projection (path, at->output),
    scale,
    same_control_input (request.closure.root, live, item, request.options)
  };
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

edit_projection::edit_projection (
    const std::shared_ptr<const frame_projection> &path, std::size_t first)
    : bounds (path->bounds (first)),
      map (_maps<space::shown> (path, first, path->steps.size ()))
{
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
            tables += stroke_scratch (*s, r);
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
