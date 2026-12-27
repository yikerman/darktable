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
           .delivery = &request.delivery,
           .assets = &request.closure.resources.assets,
           .histogram = stage.histogram.get (),
           .view = viewed ? &*plan.view : nullptr,
           .source = stage.image->source,
           .purpose = request.options.purpose };
}

// the encoding for a file or a screen can go through LittleCMS, so these
// samples have to be on the host
static image_buffer
_encoded (device_chain &chain, const render_request &request,
          const image_buffer &image, const measurement_request &measurement)
{
  chain.read_host (image);
  if (measurement.space == measurement_space::proof)
    return make_frame (request, { image, {} }).pixels;
  auto delivery = request;
  delivery.options.display.reset ();
  return encode_frame (make_frame (delivery, { image, {} }));
}

static observation
_observe (device_chain &chain, const render_request &request,
          const image_buffer &image, const measurement_request &measurement)
{
  const auto working = request.closure.root->working;
  const auto part
      = [&] { return window_of (chain, image, measurement.region); };
  switch (measurement.space)
    {
    case measurement_space::working:
      return measure (chain, image, measurement);
    case measurement_space::lab:
      return measure (chain, rgb_to_lab (chain, part (), working),
                      measurement);
    case measurement_space::linear_rec709:
      return measure (
          chain,
          change_space (chain, part (), working, DT_COLORSPACE_LIN_REC709),
          measurement);
    default:
      return measure (chain, _encoded (chain, request, image, measurement),
                      measurement);
    }
}

using layer_pictures = std::map<std::size_t, image_buffer>;

// the pictures of one stage while its steps run
struct stage_run
{
  device_chain &chain;
  const prepared_render &plan;
  const prepared_stage &stage;
  const layer_pictures &layers;
  image_buffer current;
  std::vector<observation> readings{}; // of the root
  std::optional<image_buffer> detail{};
  coverage_planes planes{};
  std::optional<image_buffer> channel{};

  const render_request &request = *plan.request;
  const std::vector<measurement_request> &wanted
      = request.options.measurements;
  const edit &image = *stage.image;

  image_buffer
  run (const image_buffer &in, const prepared_step &step,
       const operation_context &context)
  {
    return apply_operation (chain, in, step.op, context);
  }

  void
  observe (const prepared_step &step, bool before)
  {
    for (const auto index : step.measurements)
      if (wanted[index].before == before)
        readings[index] = _observe (chain, request, current, wanted[index]);
  }

  // the picture of the camera becomes one in the working space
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
            = combined ? sensor_levels{ 1, 1, 1, 1 } : step.saturation;
        detail = invoke_image (chain, current.bounds (),
                               { color_model::none, channel_role::coverage },
                               current.grid (), kernels::scharr, current,
                               1 / g[0], 1 / g[1], 1 / g[2]);
      }
    if (context.camera)
      current = apply_profile (chain, current, *context.camera);
    else if (!combined)
      {
        const auto matrix = camera_to_working (context);
        std::array<float, 9> columns;
        std::copy_n (matrix.begin (), columns.size (), columns.begin ());
        current = apply_matrix (chain, current, columns);
      }
    limit_colors ();
  }

  void
  limit_colors ()
  {
    current = clip_gamut (chain, current, image.color.gamut, image.working);
  }

  // the step takes the place of the picture and of all that follows it
  void
  replace (const prepared_step &step, const operation_context &context)
  {
    current = run (current, step, context);
    for (auto &[id, plane] : planes)
      if (plane)
        plane = run (*plane, step, context);
    if (detail)
      detail = run (*detail, step, context);
    if (channel)
      channel = run (*channel, step, context);
    if (step.input.model != step.output.model)
      enter_rgb (step, context);
  }

  image_buffer
  candidate (const prepared_step &step, operation_context context)
  {
    std::optional<image_buffer> layer;
    if (step.layer)
      {
        layer = change_space (chain, layers.at (*step.layer),
                              plan.stages[*step.layer].image->working,
                              image.working);
        if (layer->grid () != current.grid ())
          throw std::invalid_argument ("incompatible overlay samples");
        context.layer = &*layer;
      }
    if (step.op.spec->model != color_model::lab)
      return run (current, step, context);
    const auto lab = rgb_to_lab (chain, current, image.working);
    return lab_to_rgb (chain, run (lab, step, context), image.working);
  }

  void
  cover (const prepared_step &step, const image_buffer *result)
  {
    const mask_domain frame{ step.change.bounds, image.working,
                             detail ? &*detail : nullptr };
    for (const auto id : step.produce)
      {
        const auto &part = image.masks.at (id);
        std::optional<image_buffer> raster;
        if (const auto *asset = std::get_if<asset_id> (&part.value);
            asset && part.enabled)
          raster = decode_raster (request.closure.resources.assets.at (*asset),
                                  current.bounds ());
        planes.emplace (id,
                        make_coverage (chain, part, current, result, planes,
                                       raster ? &*raster : nullptr, frame));
      }
  }

  void
  take (const prepared_step &step, output_area window)
  {
    if (current.format () != step.input)
      throw std::invalid_argument ("wrong input sample format");
    const instance &item = image.stack[step.index];
    observe (step, true);
    const auto context = context_of (plan, stage, step, window);
    std::optional<image_buffer> result;
    if (step.replaces ())
      replace (step, context);
    else if (step.candidate && !step.op.spec->geometry)
      result = candidate (step, context);
    if (step.op.spec->geometry || step.replaces ())
      result = current; // what a mask of a bypassed one can compare
    cover (step, result ? &*result : nullptr);
    if (const auto &probe = request.options.channel;
        probe && probe->id == item.id && &stage == &plan.stages.back ())
      channel = channel_values (
          chain, probe->from == guide::candidate ? *result : current,
          probe->component, image.working);
    if (step.apply && !step.replaces ())
      current = context.view || !item.blend_enabled
                        || (!item.coverage && item.opacity == 1
                            && item.mode == DEVELOP_BLEND_NORMAL2)
                    ? *result
                    : blend_scene (chain, current, *result, item, planes);
    for (const auto id : step.release)
      planes.erase (id);
    observe (step, false);
  }

  void
  steps (const render_input &input)
  {
    if (image.input.kind == input_kind::rgb)
      limit_colors ();
    for (std::size_t i = input.first_step; i < stage.steps.size (); ++i)
      {
        check_canceled (plan.stop);
        const auto &step = stage.steps[i];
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
    const auto &options = request.options;
    auto plane = options.plane ? planes.at (*options.plane) : std::nullopt;
    planes.clear ();
    if (!options.detail)
      detail.reset ();
    if (current.grid () != options.grid)
      {
        const grid_map map (stage.frame.bounds, 1, options.grid);
        const auto window = wanted.empty () ? region : map.bounds ();
        const auto move = [&] (const image_buffer &part)
          { return transport (chain, part, map, window).value (); };
        current = move (current);
        if (plane)
          plane = move (*plane);
        if (detail)
          detail = move (*detail);
        if (channel)
          channel = move (*channel);
      }
    for (std::size_t i = 0; i < wanted.size (); ++i)
      if (!wanted[i].through)
        readings[i] = _observe (chain, request, current, wanted[i]);
    if (options.format.role != channel_role::coverage)
      return { current, plane, detail, std::move (readings), channel };
    if (!plane)
      throw std::invalid_argument ("requested coverage is inactive");
    return { *plane, plane, detail, std::move (readings), channel };
  }
};

static void
complete (device_chain &chain, const evaluated_image &result)
{
  chain.complete (result.pixels);
  complete (chain, result.plane);
  complete (chain, result.detail);
  complete (chain, result.channel);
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
              if (&stage == &plan.stages.back ())
                now.readings.resize (now.wanted.size ());
              now.steps (input);
              return now;
            };
          for (std::size_t i = 0; i + 1 < plan.stages.size (); ++i)
            {
              layers.emplace (i, run (plan.stages[i]).current);
              std::erase_if (
                  layers, [&] (const auto &entry)
                    { return plan.stages[entry.first].last_reader == i; });
            }
          return run (plan.stages.back ()).deliver (region);
        });
  auto &[pixels, plane, detail, readings, channel] = result.pixels;
  pixels = pixels.crop (region);
  if (plane)
    plane = plane->crop (region);
  if (detail)
    detail = detail->crop (region);
  if (channel)
    channel = channel->crop (region);
  return result;
}
}
