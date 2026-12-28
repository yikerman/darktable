#include "runtime/evaluate.h"
#include "codecs/render_assets.h"
#include "kernels/scharr.h"
#include "runtime/camera.h"
#include "runtime/camera_profile.h"
#include "runtime/coverage.h"
#include "runtime/delivery.h"
#include "runtime/point.h"
#include "runtime/spatial.h"

#include <algorithm>
#include <climits>
#include <cmath>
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
           .camera = stage.camera.get (),
           .rgb = step.output,
           .saturation = step.saturation,
           .sensor_gains = stage.sensor_gains,
           .delivery = &request.delivery,
           .assets = &request.closure.resources.assets,
           .histogram = stage.histogram.get (),
           .view = viewed ? &*plan.view : nullptr,
           .source = stage.image->source,
           .purpose = request.options.purpose,
           .filters = request.options.filters };
}

static image_buffer
_working (device_chain &chain, const render_request &request,
          const image_buffer &input)
{
  chain.read_host (input);
  return working_rgb (request, input);
}

observation
observe_pixels (device_chain &chain, const render_request &request,
                const image_buffer &image,
                const measurement_request &measurement,
                const std::optional<bound_target> &output)
{
  const auto working = request.closure.root->working;
  const auto part = [&]
    {
      const auto window = window_of (chain, image, measurement.region);
      return output ? _working (chain, request, window) : window;
    };
  switch (measurement.space)
    {
    case measurement_space::input_rgb:
      return measure (chain, image, measurement);
    case measurement_space::working:
      if (measurement.kind == measurement_kind::range || measurement.denoise)
        return measure (chain,
                        output ? _working (chain, request, image) : image,
                        measurement, working);
      return measure (chain, part (), measurement);
    case measurement_space::lab:
      return measure (chain, rgb_to_lab (chain, part (), working),
                      measurement);
    case measurement_space::linear_rec709:
      return measure (
          chain,
          change_space (chain, part (), working, DT_COLORSPACE_LIN_REC709),
          measurement);
    case measurement_space::delivery:
      if (output && output->model == color_model::rgb)
        return measure (chain, image, measurement);
      break;
    case measurement_space::proof:
      break;
    }
  // LittleCMS reads the samples on the host
  chain.read_host (image);
  evaluated_image sample{ image, {} };
  sample.output = output;
  if (measurement.space == measurement_space::proof)
    return measure (chain, make_frame (request, sample).pixels, measurement);
  return measure (chain, delivery_channels (request, sample), measurement);
}

static image_buffer
_from_camera (device_chain &chain, image_buffer rgb,
              const operation_context &context, const edit &image)
{
  if (context.camera)
    rgb = apply_profile (chain, rgb, *context.camera);
  else if (combined_colors (context.frame.facts->kind ()))
    rgb = change_space (chain, rgb, context.working, image.working);
  else
    {
      const auto matrix = camera_to_working (context);
      std::array<float, 9> columns;
      std::copy_n (matrix.begin (), columns.size (), columns.begin ());
      rgb = apply_matrix (chain, rgb, columns);
    }
  return clip_gamut (chain, rgb, image.color.gamut, image.working);
}

// a local layer can have readers on both sides of the camera profile
struct layer_picture
{
  image_buffer pixels;
  std::optional<operation_context> camera;
};
using layer_pictures = std::map<std::size_t, layer_picture>;

// the pictures of one stage while its steps run
struct stage_run
{
  device_chain &chain;
  const prepared_render &plan;
  const prepared_stage &stage;
  const layer_pictures &layers;
  image_buffer current;
  std::vector<observation> readings{}; // of the root
  operation_readings results = stage.readings;
  std::optional<image_buffer> detail{};
  coverage_planes planes{};
  std::map<instance_id, image_buffer> masks{};
  std::optional<image_buffer> channel{};
  std::optional<bound_target> output{};
  std::optional<image_buffer> gamut{};

  const render_request &request = *plan.request;
  const std::vector<measurement_request> &wanted
      = request.options.measurements;
  const edit &image = *stage.image;
  const std::size_t working_start = stage.image.working_start ();
  std::optional<operation_context> camera{};

  void
  enter_working ()
  {
    current = _from_camera (chain, current, *camera, image);
    camera.reset ();
  }

  image_buffer
  run (const image_buffer &in, const prepared_step &step,
       const operation_context &context)
  {
    return apply_operation (chain, in, step.op, context);
  }

  void
  observe (const prepared_step &step, bool before,
           const std::optional<layer_picture> &saved)
  {
    if (readings.empty ())
      return;
    for (const auto index : step.measurements)
      if (wanted[index].before == before)
        {
          const auto &m = wanted[index];
          const auto sample
              = m.space == measurement_space::input_rgb ? current
                : camera ? _from_camera (chain, current, *camera, image)
                : output && saved ? saved->pixels
                                  : current;
          readings[index] = observe_pixels (chain, request, sample, m, output);
        }
  }

  void
  enter_rgb (const prepared_step &step, const operation_context &context)
  {
    const auto &facts = *step.frame.facts;
    const bool combined = combined_colors (facts.kind ());
    if (stage.detail)
      {
        // detail measures the camera signal before white balance
        // (develop/masks/detail.c:128). those gains no longer correspond to
        // the channels of combined sensor colors
        const auto g
            = combined ? sensor_levels{ 1, 1, 1, 1 } : stage.sensor_gains;
        detail = invoke_image (chain, current.bounds (),
                               { color_model::none, channel_role::coverage },
                               current.grid (), kernels::scharr, current,
                               1 / g[0], 1 / g[1], 1 / g[2]);
      }
    camera = context;
    if (step.index + 1 == working_start)
      enter_working ();
  }

  // the step takes the place of the picture and of all that follows it
  void
  replace (const prepared_step &step, const operation_context &context)
  {
    current = run (current, step, context);
    for (auto &[id, plane] : planes)
      if (plane)
        plane = run (*plane, step, context);
    for (auto &[id, mask] : masks)
      mask = run (mask, step, context);
    if (detail)
      detail = run (*detail, step, context);
    if (channel)
      channel = run (*channel, step, context);
    if (gamut)
      gamut = run (*gamut, step, context);
    if (step.op.spec->reads != picture::rgb
        && step.output.model == color_model::rgb)
      enter_rgb (step, context);
  }

  image_buffer
  candidate (const prepared_step &step, operation_context context)
  {
    std::optional<image_buffer> layer;
    if (step.layer)
      {
        const auto &[pixels, pending] = layers.at (*step.layer);
        const auto &source = *plan.stages[*step.layer].image;
        layer = pending && !camera
                    ? _from_camera (chain, pixels, *pending, source)
                    : pixels;
        if (!camera)
          layer = change_space (chain, *layer, source.working, image.working);
        if (layer->grid () != current.grid ())
          throw std::invalid_argument ("incompatible overlay samples");
        context.layer = &*layer;
      }
    if (step.op.spec->model != color_model::lab)
      return run (current, step, context);
    const auto lab = rgb_to_lab (chain, current, image.working);
    return lab_to_rgb (chain, run (lab, step, context), image.working);
  }

  image_buffer
  sampled_raster (const pinned_asset &asset, const prepared_step &producer)
  {
    const auto window = current.bounds ();
    if (!output || !stage.resize)
      return decode_raster (asset, window);
    // a committed raster belongs to its producer at native resolution
    auto frame = producer.frame;
    frame.bounds = tag<space::input> (stage.resize->area);
    frame.scale = 1;
    const auto grid = current.grid ();
    pixel_point origin{ double (frame.bounds.x), double (frame.bounds.y) };
    for (const auto &step : std::span (stage.steps).subspan (*stage.output))
      {
        if (step.moves ())
          {
            // framing translates the photo by independently rounded offsets
            // on the two grids
            const auto native = step.op.geometry (frame);
            const auto a = native.forward ({});
            const auto b = step.change.forward ({});
            origin.x += a.x - b.x / grid.scale;
            origin.y += a.y - b.y / grid.scale;
            frame.bounds = next (native.bounds);
          }
        if (step.index == producer.index)
          break;
      }
    const frame_change map
        = grid_map (frame.bounds, 1,
                    { grid.scale, grid.offset_x + origin.x - frame.bounds.x,
                      grid.offset_y + origin.y - frame.bounds.y });
    const auto filter = request.options.filters.scaling;
    const auto reach = int (std::min (
        double (INT_MAX), std::ceil (sampling_radius (filter, grid.scale))));
    const auto need
        = source_area (map, frame.bounds, tag<space::output> (window), reach);
    return resample (chain, decode_raster (asset, need), window, grid, filter,
                     origin);
  }

  void
  cover (const prepared_step &step, const image_buffer *result,
         const std::optional<image_buffer> &published)
  {
    mask_domain frame{ step.change.bounds, image.working,
                       detail ? &*detail : nullptr };
    std::array<std::optional<image_buffer>, 2> projected;
    if (camera)
      frame.profile = [&] (const image_buffer &rgb) -> const image_buffer &
        {
          auto &side = projected[&rgb != &current];
          if (!side)
            side = _from_camera (chain, rgb, *camera, image);
          return *side;
        };
    for (const auto id : step.produce)
      {
        const auto &part = image.masks.at (id);
        auto raster = published;
        if (const auto *asset = std::get_if<asset_id> (&part.value);
            asset && part.enabled)
          raster = sampled_raster (
              request.closure.resources.assets.at (*asset), step);
        std::optional<image_buffer> input, converted;
        const auto *band = std::get_if<parametric> (&part.value);
        if (output && step.op.spec->output_effect && part.enabled && band
            && band->component >= mask_channel::jz)
          {
            input = _working (chain, request, current);
            if (part.reads (guide::candidate))
              converted = _working (chain, request, *result);
          }
        planes.emplace (
            id, make_coverage (chain, part, input ? *input : current,
                               converted ? &*converted : result, planes,
                               raster ? &*raster : nullptr, frame));
      }
    if (const auto &probe = request.options.channel;
        probe && probe->id == image.stack[step.index].id
        && &stage == &plan.stages.back ())
      {
        const auto &rgb = probe->from == guide::candidate ? *result : current;
        auto source = frame.samples (rgb, probe->component);
        if (output && step.op.spec->output_effect
            && probe->component >= mask_channel::jz)
          source = _working (chain, request, source);
        channel
            = channel_values (chain, source, probe->component, image.working);
      }
  }

  void
  take (const prepared_step &step, output_area window)
  {
    if (current.format () != step.input)
      throw std::invalid_argument ("wrong input sample format");
    const instance &item = image.stack[step.index];
    auto context = context_of (plan, stage, step, window);
    // combined sensors enter linear Rec.709 before a manual transfer
    // (iop/colorin.c:2347-2350). otherwise demosaic goes straight to working
    if (step.input.model != step.output.model && step.index + 1 < working_start
        && combined_colors (image.input.kind))
      context.working = DT_COLORSPACE_LIN_REC709;
    // a disabled working operation can still supply a candidate or a mask
    std::optional<layer_picture> saved;
    if (camera && !step.apply && stage.image.needs_working (step.index))
      {
        saved.emplace (current, camera);
        enter_working ();
      }
    else if (output && !step.op.spec->output_effect)
      {
        saved.emplace (current, camera);
        current = _working (chain, request, current);
      }
    observe (step, true, saved);
    std::optional<typed_settings> reading;
    if (step.reading != reading_domain::none)
      context.reading = &reading;
    std::optional<image_buffer> result, raster;
    if (step.frame.raster)
      context.raster = &raster;
    if (step.replaces ())
      replace (step, context);
    else if (step.candidate && !step.op.spec->geometry)
      result = candidate (step, context);
    if (step.op.spec->geometry || step.replaces ())
      result = current; // what a mask of a bypassed one can compare
    cover (step, result ? &*result : nullptr, raster);
    if (step.apply && !step.replaces ())
      current = context.view || !item.blend_enabled || !item.has_blend ()
                    ? *result
                    : blend_scene (chain, current, *result, item, planes,
                                   step.publish_mask ? &raster : nullptr);
    if (step.publish_mask && raster)
      masks.emplace (item.id, std::move (*raster));
    for (const auto id : step.release)
      planes.erase (id);
    if (reading)
      results.emplace (item.id, std::move (*reading));
    observe (step, false, saved);
    if (saved)
      {
        current = std::move (saved->pixels);
        camera = saved->camera;
      }
  }

  void
  resize (const grid_map &map, pixel_rect window)
  {
    const auto move = [&] (image_buffer &part)
      {
        part = transport (chain, part, map, request.options.filters.scaling,
                          window)
                   .value ();
      };
    move (current);
    for (auto &[id, plane] : planes)
      if (plane)
        move (*plane);
    for (auto &[id, mask] : masks)
      move (mask);
    if (detail)
      move (*detail);
    if (channel)
      move (*channel);
  }

  void
  steps (const render_input &input)
  {
    if (stage.retained)
      {
        for (const auto &[id, mask] : stage.retained->masks)
          masks.emplace (id, mask.crop (current.bounds ()));
        for (const auto &[id, plane] : stage.retained->planes)
          planes.emplace (
              id, plane ? std::optional{ plane->crop (current.bounds ()) }
                        : std::nullopt);
      }
    if (image.input.kind == input_kind::rgb)
      current = clip_gamut (chain, current, image.color.gamut, image.working);
    for (std::size_t i = input.first_step; i < stage.steps.size (); ++i)
      {
        check_canceled (plan.stop);
        const auto &step = stage.steps[i];
        if (camera && step.index >= working_start)
          enter_working ();
        if (i == stage.output)
          {
            if (stage.resize)
              resize (*stage.resize, input.windows.empty ()
                                         ? stage.resize->bounds ()
                                         : input.windows.back ());
            chain.read_host (current);
            gamut = output_gamut (request, current);
            current = output_rgb (request, current);
            output = request.delivery;
          }
        take (step, !step.moves () ? tag<space::output> (current.bounds ())
                    : input.windows.empty ()
                        ? step.change.bounds
                        : tag<space::output> (input.windows[i + 1]));
      }
    if (current.format ().model != color_model::rgb)
      throw std::invalid_argument ("expected working RGB");
  }

  // what the request wants of the root, on its grid
  evaluated_image
  deliver (pixel_rect region)
  {
    if (camera)
      enter_working ();
    const auto &options = request.options;
    if (!options.detail)
      detail.reset ();
    if (current.grid () != options.grid)
      {
        const grid_map map (stage.frame.bounds, 1, options.grid);
        resize (map, readings.empty () ? region : map.bounds ());
      }
    auto plane = options.plane ? planes.at (*options.plane) : std::nullopt;
    for (std::size_t i = 0; i < readings.size (); ++i)
      if (!wanted[i].through)
        readings[i]
            = observe_pixels (chain, request, current, wanted[i], output);
    if (options.format.role != channel_role::coverage)
      return { current,
               plane,
               detail,
               std::move (readings),
               channel,
               output,
               std::move (results),
               gamut,
               std::move (masks) };
    if (!plane)
      throw std::invalid_argument ("requested coverage is inactive");
    return { *plane, plane, detail, std::move (readings), channel };
  }
};

void
retain_sensor (const prepared_render &plan, prepared_stage &stage,
               image_buffer pixels, std::size_t end)
{
  device_stats stats{ backend::cpu };
  device_chain chain (stats, memory_budget (SIZE_MAX), plan.stop);
  const layer_pictures layers;
  stage_run run{ chain, plan, stage, layers, std::move (pixels) };
  std::size_t i = 0;
  for (; i < end; ++i)
    {
      check_canceled (plan.stop);
      auto &step = stage.steps[i];
      if (const auto resolve = resolver_for (step.op.spec->name);
          resolve && step.needs_everything ())
        {
          const auto context
              = context_of (plan, stage, step, step.change.bounds);
          step.op.settings = resolve (run.current, step.op.settings, context);
          if (i + 1 == end)
            break;
        }
      if (!step.measurements.empty ())
        throw std::invalid_argument ("measurement of a sensor mosaic");
      run.take (step, step.change.bounds);
    }
  stage.readings = std::move (run.results);
  stage.retained.emplace (i, std::move (run.current), std::move (run.planes),
                          std::move (run.masks));
}

device_result<image_buffer>
evaluate_prefix (const prepared_render &plan, const prepared_stage &prefix,
                 const render_input &input, bool working, backend target,
                 const memory_budget &budget)
{
  return run_device (target, budget, plan.stop,
                     [&] (device_chain &chain)
                       {
                         const layer_pictures layers;
                         stage_run run{ chain, plan, prefix, layers,
                                        input.pixels };
                         run.steps (input);
                         if (working && run.camera)
                           run.enter_working ();
                         return run.current;
                       });
}

static void
complete (device_chain &chain, const evaluated_image &result)
{
  chain.complete (result.pixels);
  complete (chain, result.plane);
  complete (chain, result.detail);
  complete (chain, result.channel);
  complete (chain, result.gamut);
  for (const auto &[id, mask] : result.masks)
    chain.complete (mask);
}

device_result<evaluated_image>
evaluate (const prepared_render &plan,
          const std::function<render_input (const prepared_stage &)> &load,
          pixel_rect region, const memory_budget &budget)
{
  // dependency order makes a local self-view an earlier evaluation of the same
  // original. no recursive renderer or lookup of a live version is needed.
  auto result = run_device (
      plan.device, budget, plan.stop,
      [&] (device_chain &chain)
        {
          layer_pictures layers;
          const auto run = [&] (const prepared_stage &stage)
            {
              auto input = load (stage);
              stage_run now{ chain, plan, stage, layers,
                             std::move (input.pixels) };
              if (input.observe && &stage == &plan.stages.back ())
                now.readings.resize (now.wanted.size ());
              now.steps (input);
              return now;
            };
          for (std::size_t i = 0; i + 1 < plan.stages.size (); ++i)
            {
              const auto now = run (plan.stages[i]);
              layers.emplace (i, layer_picture{ now.current, now.camera });
              std::erase_if (
                  layers, [&] (const auto &entry)
                    { return plan.stages[entry.first].last_reader == i; });
            }
          return run (plan.stages.back ()).deliver (region);
        });
  auto &image = result.pixels;
  image.pixels = image.pixels.crop (region);
  for (auto &[id, mask] : image.masks)
    mask = mask.crop (region);
  for (auto *plane :
       { &image.plane, &image.detail, &image.channel, &image.gamut })
    if (*plane)
      *plane = (*plane)->crop (region);
  return result;
}
}
