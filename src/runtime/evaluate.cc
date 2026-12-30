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
           .view = step.frame.view,
           .source = stage.image->source,
           .purpose = request.options.purpose,
           .filters = request.options.filters,
           .instance = stage.image->stack[step.index].id };
}

static image_buffer
_working (device_chain &chain, const render_request &request,
          const image_buffer &input)
{
  chain.read_host (input);
  return working_rgb (request, input);
}

pixel_rect
picker_window (const measurement_request &measurement, pixel_rect bounds)
{
  if (!contains (bounds, measurement.region))
    throw std::out_of_range ("window outside image");
  return measurement.denoise ? grown (measurement.region, 2, bounds)
                             : measurement.region;
}

observation
observe_pixels (device_chain &chain, const render_request &request,
                const image_buffer &source,
                const measurement_request &measurement,
                const std::optional<bound_target> &output, pixel_rect frame)
{
  const auto &options = request.options;
  auto image = source;
  if (measurement.grid == measurement_grid::preview
      && image.grid () != options.grid)
    {
      const grid_map map (frame, 1, options.grid);
      image = transport (chain, source, map, options.filters.scaling,
                         picker_window (measurement, map.bounds ()))
                  .value ();
    }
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
    case measurement_space::lch:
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
struct stage_run : stage_pixels
{
  device_chain &chain;
  const prepared_render &plan;
  const prepared_stage &stage;
  const layer_pictures &layers;
  std::vector<observation> readings{}; // of the root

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
          readings[index]
              = observe_pixels (chain, request, sample, m, output,
                                before ? pixel_rect (step.frame.bounds)
                                       : pixel_rect (step.change.bounds));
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
    if (!step.frame.monitor_codes)
      {
        camera = context;
        if (step.index + 1 == working_start)
          enter_working ();
      }
  }

  void
  move_planes (const prepared_step &step, const operation_context &context)
  {
    for (auto &[id, plane] : planes)
      if (plane)
        plane = run (*plane, step, context);
    for (auto &[id, mask] : masks)
      mask = run (mask, step, context);
    if (detail)
      detail = run (*detail, step, context);
    for (auto *plane : { &channel, &selection })
      if (*plane)
        *plane = run (**plane, step, context);
    if (gamut)
      gamut = run (*gamut, step, context);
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
        context.layer = &*layer;
      }
    if (step.op.spec->model != color_model::lab)
      return run (current, step, context);
    const auto lab = rgb_to_lab (chain, current, image.working);
    auto result = run (lab, step, context);
    if (context.view && step.op.spec->view_kind == view_result::mask)
      return current;
    return lab_to_rgb (chain, result, image.working);
  }

  image_buffer
  sampled_raster (const pinned_asset &asset, const prepared_step &producer,
                  pixel_rect window)
  {
    if (!producer.raster_grid)
      return decode_raster (asset, window);
    const auto &map = *producer.raster_grid;
    const auto grid = current.grid ();
    const pixel_point origin{ map.area.x + map.grid.offset_x - grid.offset_x,
                              map.area.y + map.grid.offset_y - grid.offset_y };
    const auto filter = request.options.filters.scaling;
    const auto reach = int (std::min (
        double (INT_MAX), std::ceil (sampling_radius (filter, grid.scale))));
    const auto need
        = source_area (frame_change (map), tag<space::input> (map.area),
                       tag<space::output> (window), reach);
    return resample (chain, decode_raster (asset, need), window, grid, filter,
                     origin);
  }

  void
  cover (const prepared_step &step, const image_buffer *result,
         const std::optional<image_buffer> &published, mask_domain frame)
  {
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
              request.closure.resources.assets.at (*asset), step,
              frame.warp ? frame.source : current.bounds ());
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
  take (const prepared_step &step, output_area window,
        const guide_lookup *guides = nullptr)
  {
    if (current.format () != step.input)
      throw std::invalid_argument ("wrong input sample format");
    const instance &item = image.stack[step.index];
    auto context = context_of (plan, stage, step, window);
    context.guides = guides;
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
    if (context.view && step.op.spec->view_kind == view_result::mask)
      context.raster = &selection;
    else if (step.frame.raster)
      context.raster = &raster;
    if (step.moves ())
      move_planes (step, context);
    if (step.replaces ())
      {
        current = run (current, step, context);
        if (step.op.spec->reads != picture::rgb
            && step.output.model == color_model::rgb)
          enter_rgb (step, context);
        result = current;
      }
    else if (step.candidate && step.op.spec->preserves_frame ())
      result = candidate (step, context);
    else if (step.op.spec->geometry)
      result = current; // what a mask of a bypassed one can compare

    mask_domain frame{ step.change.bounds, image.working,
                       detail ? &*detail : nullptr };
    if (step.apply && step.op.spec->blend_geometry)
      {
        frame.source = current.bounds ();
        frame.warp = [&] (const image_buffer &plane)
          { return run (plane, step, context); };
        current = window_of (chain, current, window);
      }
    cover (step, result ? &*result : nullptr, raster, std::move (frame));
    if (step.apply && !step.replaces ())
      current = context.view || !item.blend_enabled || !item.has_blend ()
                    ? *result
                    : blend_scene (chain, current, *result, item, planes,
                                   step.publish_mask ? &raster : nullptr,
                                   step.suppress_mask);
    if (context.view && request.options.view->monitor_codes)
      camera.reset ();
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
    for (auto *plane : { &channel, &selection })
      if (*plane)
        move (**plane);
  }

  void
  steps (const render_input &input, std::size_t end = SIZE_MAX)
  {
    if (!input.resume && stage.retained)
      {
        for (const auto &[id, mask] : stage.retained->masks)
          masks.emplace (id, mask.crop (current.bounds ()));
        for (const auto &[id, plane] : stage.retained->planes)
          planes.emplace (
              id, plane ? std::optional{ plane->crop (current.bounds ()) }
                        : std::nullopt);
      }
    if (!input.resume && image.input.kind == input_kind::rgb)
      current = clip_gamut (chain, current, image.color.gamut, image.working);
    for (std::size_t i = input.first_step;; ++i)
      {
        check_canceled (plan.stop);
        const bool resumed = input.resume && i == input.first_step;
        if (!resumed && stage.resize && i == stage.resize->before)
          resize (stage.resize->map, input.windows.empty ()
                                         ? stage.resize->map.bounds ()
                                         : input.windows.back ());
        // an analysis prefix can end immediately after resizing
        if (i == stage.steps.size ())
          break;
        const auto &step = stage.steps[i];
        if (camera && step.index >= working_start)
          enter_working ();
        if (!resumed && i == stage.output)
          {
            chain.read_host (current);
            gamut = output_gamut (request, current);
            current = output_rgb (request, current);
            output = request.delivery;
          }
        if (i == end)
          break;
        take (step,
              !step.moves () ? tag<space::output> (current.bounds ())
              : input.windows.empty ()
                  ? step.change.bounds
                  : tag<space::output> (input.windows[i + 1]),
              input.guides);
      }
    if (current.format ().model != color_model::rgb
        && !(plan.probe && &stage == &plan.stages.back ()
             && current.format () == plan.probe->input))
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
    if (plan.probe && plan.probe->op.spec->model == color_model::lab)
      current = rgb_to_lab (chain, window_of (chain, current, region),
                            image.working);
    auto plane = options.plane ? planes.at (*options.plane) : selection;
    for (std::size_t i = 0; i < readings.size (); ++i)
      if (!wanted[i].through)
        readings[i] = observe_pixels (chain, request, current, wanted[i],
                                      output, current.bounds ());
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
  stage_run run{
    { std::move (pixels), stage.readings }, chain, plan, stage, layers
  };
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
                         stage_run run{ { input.pixels, prefix.readings },
                                        chain,
                                        plan,
                                        prefix,
                                        layers };
                         run.steps (input);
                         if (working && run.camera)
                           run.enter_working ();
                         return run.current;
                       });
}

static void
complete (device_chain &chain, const stage_pixels &result)
{
  chain.complete (result.current);
  complete (chain, result.detail);
  complete (chain, result.channel);
  complete (chain, result.selection);
  complete (chain, result.gamut);
  for (const auto &[id, mask] : result.masks)
    chain.complete (mask);
  for (const auto &[id, plane] : result.planes)
    complete (chain, plane);
}

device_result<stage_pixels>
evaluate_band (const prepared_render &plan, const render_input &input,
               std::size_t end, const memory_budget &budget)
{
  return run_device (plan.device, budget, plan.stop,
                     [&] (device_chain &chain) -> stage_pixels
                       {
                         const layer_pictures layers;
                         const auto &stage = plan.stages.back ();
                         stage_run run{ { input.pixels, stage.readings },
                                        chain,
                                        plan,
                                        stage,
                                        layers };
                         run.steps (input, end);
                         return run;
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
          pixel_rect region, const memory_budget &budget,
          std::size_t workspace)
{
  // dependency order makes a local self-view an earlier evaluation of the same
  // original. no recursive renderer or lookup of a live version is needed.
  memory_budget::claim held;
  auto result = run_device (
      plan.device, budget, plan.stop,
      [&] (device_chain &chain)
        {
          // keep unmanaged scratch through device completion, then release it
          // before a CPU replay
          if (workspace)
            {
              held.reset ();
              const auto copies = chain.target () == backend::cpu ? 1 : 2;
              held = budget.reserve (
                  operation_memory{ workspace }.bytes (copies), plan.stop);
            }
          layer_pictures layers;
          const auto run = [&] (const prepared_stage &stage)
            {
              auto input = load (stage);
              stage_pixels pixels{ std::move (input.pixels), stage.readings };
              if (input.resume)
                pixels = chain.target () == backend::cpu
                             ? std::move (*input.resume)
                             : *input.resume;
              stage_run now{ std::move (pixels), chain, plan, stage, layers };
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
