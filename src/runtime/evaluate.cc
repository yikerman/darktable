#include "runtime/evaluate.h"
#include "codecs/render_assets.h"
#include "kernels/scharr.h"
#include "runtime/camera.h"
#include "runtime/coverage.h"
#include "runtime/delivery.h"
#include "runtime/point.h"
#include "runtime/spatial.h"

#include <algorithm>
#include <stdexcept>

namespace dt
{
operation_context
context_of (const prepared_render &plan, const prepared_stage &stage,
            const prepared_step &step, pixel_rect window)
{
  const auto &request = *plan.request;
  const bool viewed
      = plan.view && &stage == &plan.stages.back ()
        && stage.image->stack[step.index].id == request.options.view->id;
  return { .frame = step.frame,
           .window = tag<space::output> (window),
           .working = stage.image->working,
           .rgb = step.output,
           .saturation = step.saturation,
           .delivery = &request.delivery,
           .assets = &request.closure.resources.assets,
           .histogram = stage.histogram.get (),
           .view = viewed ? &*plan.view : nullptr };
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

static image_buffer
_in_working_space (const image_buffer &layer,
                   dt_colorspaces_color_profile_type_t from,
                   dt_colorspaces_color_profile_type_t to, device_chain *chain)
{
  return from == to ? layer
                    : lab_to_rgb (rgb_to_lab (layer, from, chain), to, chain);
}

static evaluated_image
_stage (const prepared_render &plan, const prepared_stage &stage,
        render_input input, const std::map<std::size_t, image_buffer> &layers,
        pixel_rect region, device_chain *chain = nullptr,
        device_stats *execution = nullptr)
{
  const auto &request = *plan.request;
  const auto &options = request.options;
  const bool root = &stage == &plan.stages.back ();
  const edit &image = *stage.image;
  auto current = std::move (input.pixels);
  std::optional<image_buffer> detail;
  coverage_planes planes;
  std::vector<observation> readings (root ? options.measurements.size () : 0);
  const auto run = [&] (const image_buffer &in, const prepared_step &step,
                        const operation_context &context)
    {
      if (chain)
        return apply_operation (*chain, in, step.op, context);
      const auto result = run_operation (in, step.op, context, plan.device,
                                         memory_budget (SIZE_MAX), plan.stop);
      if (execution)
        *execution += result.stats;
      return result.pixels;
    };
  // the picture of the camera becomes one in the working space
  const auto enter_rgb = [&] (const prepared_step &step)
    {
      const auto &facts = *step.frame.facts;
      const bool combined = combined_colors (facts.kind ());
      if (stage.detail)
        {
          // detail measures the camera signal before white balance
          // (develop/masks/detail.c:128). those gains no longer correspond to
          // the channels of combined sensor colors
          const auto g
              = combined ? sensor_levels{ 1, 1, 1, 1 } : step.saturation;
          detail = invoke_image (chain, current.bounds (),
                                 { color_model::none, channel_role::coverage },
                                 current.grid (), kernels::scharr, current,
                                 1 / g[0], 1 / g[1], 1 / g[2]);
        }
      if (combined)
        return;
      const auto matrix = camera_to_working (facts, image.working);
      std::array<float, 9> columns;
      std::copy_n (matrix.begin (), columns.size (), columns.begin ());
      current = apply_matrix (current, columns, chain);
    };
  const auto produce
      = [&] (const prepared_step &step, const image_buffer *candidate)
    {
      const mask_domain frame{ step.change.bounds, image.working,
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

  for (std::size_t i = input.first_step; i < stage.steps.size (); ++i)
    {
      check_canceled (plan.stop);
      const auto &step = stage.steps[i];
      if (current.format () != step.input)
        throw std::invalid_argument ("wrong input sample format");
      const instance &item = image.stack[step.index];
      for (auto index : step.measurements)
        if (options.measurements[index].before)
          readings[index]
              = _observe (request, current, options.measurements[index]);
      auto context
          = context_of (plan, stage, step,
                        !step.moves ()           ? current.bounds ()
                        : input.windows.empty () ? step.change.bounds
                                                 : input.windows[i + 1]);
      std::optional<image_buffer> candidate;
      if (step.replaces ())
        {
          current = run (current, step, context);
          for (auto &[id, plane] : planes)
            if (plane)
              plane = run (*plane, step, context);
          if (detail)
            detail = run (*detail, step, context);
          if (step.input.model != step.output.model)
            enter_rgb (step);
          candidate = current;
        }
      else if (step.op.spec->geometry)
        candidate = current; // what a mask of a bypassed one can compare
      else if (step.candidate)
        {
          std::optional<image_buffer> layer;
          if (step.layer)
            {
              layer
                  = _in_working_space (layers.at (*step.layer),
                                       plan.stages[*step.layer].image->working,
                                       image.working, chain);
              if (layer->grid () != current.grid ())
                throw std::invalid_argument ("incompatible overlay samples");
              context.layer = &*layer;
            }
          candidate = step.op.spec->model == color_model::lab
                          ? lab_to_rgb (run (rgb_to_lab (current,
                                                         image.working, chain),
                                             step, context),
                                        image.working, chain)
                          : run (current, step, context);
        }
      produce (step, candidate ? &*candidate : nullptr);
      if (step.apply && !step.replaces ())
        current = context.view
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
      const grid_map map (stage.frame.bounds, 1, options.grid);
      const auto window
          = options.measurements.empty () ? region : map.bounds ();
      auto result = transport ({ current, planes }, map, window).value ();
      current = std::move (result.pixels);
      planes = std::move (result.masks);
      if (detail)
        detail = transport ({ *detail, {} }, map, window)->pixels;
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

evaluated_image
evaluate_window (const prepared_render &plan, render_input input,
                 pixel_rect region, device_stats *execution,
                 std::size_t device_limit)
{
  const auto &stage = plan.stages.back ();
  const auto &options = plan.request->options;
  // planes and resampling are still computed on the host
  const bool resident
      = plan.device != backend::cpu && !options.plane && !options.detail
        && options.grid == sample_grid{ stage.frame.scale }
        && std::ranges::any_of (stage.steps.begin () + input.first_step,
                                stage.steps.end (), &prepared_step::apply);
  if (!resident)
    return _stage (plan, stage, std::move (input), {}, region, nullptr,
                   execution);
  auto result = run_device (
      plan.device, memory_budget (device_limit), plan.stop,
      [&] (device_chain &chain)
        { return _stage (plan, stage, input, {}, region, &chain).pixels; });
  if (execution)
    *execution = result.stats;
  return { result.pixels.crop (region), {} };
}

evaluated_image
evaluate_frame (
    const prepared_render &plan,
    const std::function<render_input (const prepared_stage &)> &load,
    std::size_t retained_limit)
{
  // dependency order makes a local self-view an earlier evaluation of the same
  // original. no recursive renderer or lookup of a live version is needed.
  std::map<std::size_t, image_buffer> layers;
  for (std::size_t i = 0; i + 1 < plan.stages.size (); ++i)
    {
      const auto &stage = plan.stages[i];
      const pixel_rect frame = stage.frame.bounds;
      const auto bytes
          = std::size_t (frame.width) * frame.height * 4 * sizeof (float);
      if (bytes > retained_limit)
        throw std::bad_alloc ();
      retained_limit -= bytes;
      layers.emplace (
          i, _stage (plan, stage, load (stage), layers, frame).pixels);
      std::erase_if (layers,
                     [&] (const auto &entry)
                       {
                         if (plan.stages[entry.first].last_reader != i)
                           return false;
                         retained_limit
                             += entry.second.raw ()->number_of_elements ()
                                * sizeof (float);
                         return true;
                       });
    }
  const auto &root = plan.stages.back ();
  return _stage (plan, root, load (root), layers,
                 plan.request->options.region);
}
}
