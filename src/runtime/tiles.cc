/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/tiles.h"
#include "dt_hl_copy_window_cpu.h"
#include "runtime/coverage.h"
#include "runtime/point.h"
#include "runtime/spatial.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

namespace dt
{
// an RGB resolver reads its small result back before returning settings
static void
complete (device_chain &, const typed_settings &)
{
}
namespace
{
std::size_t
_pixels (pixel_rect r)
{
  return std::size_t (r.width) * r.height;
}

std::size_t
_largest (const std::vector<pixel_rect> &windows, std::size_t first)
{
  return std::ranges::max (windows | std::views::drop (first)
                           | std::views::transform (_pixels));
}

// geometry.cc computes both tap tables and the horizontal rows at root
std::size_t
_resample_scratch (pixel_rect source, pixel_rect output,
                   const render_options &options, std::size_t bytes)
{
  const auto pitch = std::ceil (
      2 * sampling_radius (options.filters.scaling, options.grid.scale));
  const auto extra = pitch * 8 * (double (output.width) + output.height)
                     + 16. * output.width * source.height;
  if (extra >= double (SIZE_MAX - bytes))
    throw std::bad_alloc ();
  return bytes + std::size_t (extra);
}

struct footprint
{
  const prepared_stage &stage;
  const std::size_t start; // the step that tiles begin with
  const bool shared_pool;
  std::vector<int> mask_radius;
  bool whole = false;
  std::optional<std::size_t> ordered{};
  std::size_t planes = 0, reframed = 0;
  std::size_t mask_scratch = 0, mask_tables = 0;
  std::size_t external = 0;

  explicit footprint (const prepared_stage &stage,
                      std::optional<std::size_t> resume = {})
      : stage (stage),
        start (resume.value_or (stage.retained ? stage.retained->step : 0)),
        shared_pool (resume.has_value ()), mask_radius (stage.steps.size ()),
        planes (stage.retained ? stage.retained->planes.size ()
                                     + stage.retained->masks.size ()
                               : 0)
  {
    for (std::size_t i = start; i < stage.steps.size (); ++i)
      {
        const auto &step = stage.steps[i];
        const pixel_rect frame = step.change.bounds;
        planes += step.produce.size () + step.publish_mask;
        if (stage.output && i >= *stage.output && !step.op.spec->output_effect)
          external = std::max<std::size_t> (external, 8);
        whole |= step.frame.view
                 && step.op.spec->view_kind == view_result::whole_picture;
        if (step.candidate && !step.op.spec->analysis
            && step.needs_everything ())
          {
            if (!whole && step.op.spec->output_effect)
              ordered = i;
            whole = true;
          }
        reframed += step.moves ();
        for (const auto id : step.produce)
          {
            const auto &part = stage.image->masks.at (id);
            if (!part.enabled)
              continue;
            const auto refine = [&] (const refinement &r)
              {
                const int side = std::max (frame.width, frame.height);
                auto &radius = mask_radius[i];
                if (r.feather > 0)
                  {
                    radius = std::min<std::int64_t> (
                        side,
                        radius
                            + 2LL
                                  * feather_radius (r.feather,
                                                    step.frame.scale, frame));
                    // guided_filter.h materializes 13 moment planes, their
                    // transposes and the coefficient means
                    mask_scratch
                        = std::max (mask_scratch, 64 * sizeof (float));
                  }
                if (r.details != 0)
                  {
                    radius = std::min<std::int64_t> (side, radius + 6LL);
                    mask_scratch = std::max (mask_scratch, 4 * sizeof (float));
                  }
                if (r.blur > 0)
                  {
                    whole = true;
                    mask_scratch
                        = std::max (mask_scratch, 10 * sizeof (float));
                  }
              };
            refine (part.refine);
            if (auto *group = std::get_if<mask_group> (&part.value))
              for (const auto &member : group->members)
                if (member.enabled)
                  refine (member.refine);
            if (auto *s = std::get_if<stroke> (&part.value))
              mask_tables += stroke_scratch (*s, frame);
            if (auto *band = std::get_if<parametric> (&part.value))
              {
                mask_tables += DEVELOP_BLENDIF_PARAMETER_ITEMS
                               * DEVELOP_BLENDIF_SIZE * sizeof (float);
                if (!shared_pool && band->component >= mask_channel::lab_l)
                  mask_scratch = std::max (mask_scratch, 4 * sizeof (float));
                // decoding both guides can hold the first while the other
                // still has its linear intermediate (frame_output.cc:186)
                if (stage.output && i >= *stage.output
                    && band->component >= mask_channel::jz)
                  external = 12;
              }
          }
      }
  }

  sample_grid
  grid () const
  {
    return { stage.frame.scale };
  }

  std::vector<pixel_rect>
  frames () const
  {
    std::vector<pixel_rect> result;
    for (const auto &step : stage.steps)
      result.push_back (step.frame.bounds);
    result.push_back (stage.frame.bounds);
    if (stage.resize)
      {
        result.push_back (stage.resize->map.bounds ());
        result[stage.resize->before] = stage.resize->map.area;
      }
    return result;
  }

  // the part of each frame that a window of the result depends on
  std::vector<pixel_rect>
  windows (pixel_rect wanted, const render_options &options) const
  {
    auto result = frames ();
    // the input window must enclose both edge taps
    const auto needed = [&] (const grid_map &map)
      {
        return map
            .required (wanted, sampling_radius (options.filters.scaling,
                                                map.grid.scale))
            .value ();
      };
    const auto before_resize = [&] (std::size_t i)
      {
        if (stage.resize && i == stage.resize->before)
          {
            result.back () = wanted;
            wanted = needed (stage.resize->map);
          }
      };
    if (!stage.resize && options.grid != grid ())
      wanted = needed (grid_map (stage.frame.bounds, 1, options.grid));
    before_resize (stage.steps.size ());
    for (std::size_t i = stage.steps.size (); i > start; --i)
      {
        const auto &step = stage.steps[i - 1];
        int radius = mask_radius[i - 1];
        // the detail plane compares neighbors in the picture of the sensor
        if (stage.detail && step.input.model != step.output.model)
          radius += 2;
        wanted = grown (wanted, radius, pixel_rect (step.change.bounds));
        // even a one-ulp difference at a vector tail can invert an entire scan
        if (stage.frame.before_scan && step.output.model == color_model::rgb)
          {
            wanted.x = step.change.bounds.x;
            wanted.width = step.change.bounds.width;
          }
        result[i] = wanted;
        if (step.candidate && (step.apply || step.op.spec->preserves_frame ()))
          wanted = step.op.needs (step.frame, tag<space::output> (wanted));
        before_resize (i - 1);
      }
    if (stage.frame.before_scan && stage.image->input.kind == input_kind::rgb
        && stage.image->color.gamut != color_gamut::unlimited)
      {
        wanted.x = result[start].x;
        wanted.width = result[start].width;
      }
    result[start] = wanted;
    return result;
  }

  std::size_t
  workspace (std::size_t count, std::size_t lanes) const
  {
    constexpr auto limit = std::numeric_limits<std::size_t>::max ();
    auto bytes = operation_memory{ lanes * sizeof (float) }.bytes (count);
    if (mask_tables > limit - bytes
        || mask_scratch > (limit - bytes - mask_tables) / count)
      throw std::bad_alloc ();
    bytes += mask_tables + count * mask_scratch;
    std::size_t peak = 0;
    for (const auto &step : std::span (stage.steps).subspan (start))
      if (step.candidate)
        {
          auto cost = step.op.memory (step.frame);
          if (shared_pool)
            cost.managed_bytes_per_pixel = 0;
          peak = std::max (peak, cost.bytes (count));
        }
    if (peak > limit - bytes)
      throw std::bad_alloc ();
    return bytes + peak;
  }

  // after assembly the chain charges each live image directly. only external
  // conversions, kernel scratch and a possible final resize remain
  std::size_t
  remaining (const render_options &options) const
  {
    std::size_t count
        = std::max (_pixels (stage.frame.bounds), _pixels (options.region));
    for (const auto &step : std::span (stage.steps).subspan (start))
      count = std::max (count, _pixels (step.frame.bounds));
    const bool decode_channel
        = stage.output && options.channel
          && options.channel->component >= mask_channel::jz;
    auto bytes = workspace (
        count, std::max<std::size_t> (external, decode_channel ? 8 : 0));
    if (!stage.resize && options.grid != grid ())
      bytes = _resample_scratch (stage.frame.bounds, options.region, options,
                                 bytes);
    return bytes;
  }

  std::size_t
  scratch (const std::vector<pixel_rect> &windows, pixel_rect output,
           const render_options &options) const
  {
    // conservative peak across the step loop: source, current, converted
    // input, candidate and converted output, plus scalar planes during
    // transport. a measurement between two steps needs no more, because it
    // has only the current picture beside its window and two conversions
    const auto count = std::max (_largest (windows, start), _pixels (output));
    const auto scalar = planes + 2
                        + int (options.channel || options.mask_view ())
                        + int (stage.output && options.gamut);
    // an RGB prefix borrows the original. until delivery the peak is a
    // round trip through Lab, or just clipping and encoding for an empty one
    const bool borrowed
        = stage.frame.before_scan && stage.image->input.kind == input_kind::rgb
          && (!stage.output || *stage.output == stage.steps.size ());
    const auto pictures = borrowed ? (stage.steps.empty () ? 3 : 4) : 5;
    auto bytes = workspace (count, pictures * 4 + 2 * scalar);
    if (stage.resize || options.grid != grid ())
      {
        const auto source
            = stage.resize ? windows[stage.resize->before] : windows.back ();
        if (stage.resize)
          output = windows.back ();
        bytes = _resample_scratch (source, output, options, bytes);
      }
    return bytes;
  }

  // a device has a copy of its own of each image. the view of a window in a
  // larger image spans its full rows
  std::size_t
  on_device (std::size_t bytes, const decoded_image &original,
             pixel_rect source) const
  {
    const auto row
        = stage.retained ? stage.retained->pixels.row_stride ()
          : original.integer_mosaic ()
              ? source.width
              : std::get<image_buffer> (original.pixels).row_stride ();
    constexpr auto limit = std::numeric_limits<std::size_t>::max ();
    const auto span = std::size_t (row) * sizeof (float) * source.height;
    if (bytes > (limit - span) / 2)
      throw std::bad_alloc ();
    return 2 * bytes + span;
  }
};

void
_copy (const image_buffer &tile, image_buffer &target)
{
  auto destination = target.crop (tile.bounds ());
  if (dt_hl_copy_window_cpu (tile.raw (), 0, 0, destination.raw ()))
    throw std::runtime_error ("tile assembly failed");
}

constexpr std::size_t column = scope_counts::bins * 4 * sizeof (std::uint32_t);

std::size_t
_report_scratch (const prepared_step &step)
{
  // histogram partials span 64 rows. the focused hue histogram instead
  // keeps a floating point accumulator per input column
  const auto frame = step.frame.bounds;
  return column
         * (step.reading == reading_domain::focused_input
                ? std::size_t (frame.width) + 1
                : 2 + (std::size_t (frame.height) + 63) / 64);
}

struct tile_job
{
  const decoded_image &original;
  const memory_budget &budget;
  tile_options &options;
  std::stop_token stop;
  tile_stats stats{};

  void
  count (const device_stats &device, bool output = true)
  {
    stats.device_tiles += output && device.target != backend::cpu;
    stats.submitted += device.submitted;
    stats.uploaded += device.uploaded;
    stats.downloaded += device.downloaded;
    if (device.retry_code)
      stats.retry_code = device.retry_code;
  }

  void
  tiles (const footprint &support, const render_options &settings,
         const auto &consume) const
  {
    const auto region = settings.region;
    const bool bands = support.stage.frame.before_scan;
    const auto render = [&] (auto &self, pixel_rect tile) -> void
      {
        check_canceled (stop);
        const auto windows = support.windows (tile, settings);
        const auto source = windows[support.start];
        memory_budget::claim scratch;
        auto bytes = support.scratch (windows, tile, settings);
        if (options.device != backend::cpu)
          bytes = support.on_device (bytes, original, source);
        try
          {
            scratch = budget.reserve (bytes, stop);
            // the first band also allocates the live values at the cut
            if (bands)
              {
                consume (tile, windows, memory_budget (bytes));
                return;
              }
          }
        catch (const std::bad_alloc &)
          {
            scratch.reset ();
            if ((bands || tile.width == 1) && tile.height == 1)
              throw;
            auto a = tile, b = tile;
            if (!bands && tile.width >= tile.height)
              {
                a.width /= 2;
                b.x += a.width;
                b.width -= a.width;
              }
            else
              {
                a.height /= 2;
                b.y += a.height;
                b.height -= a.height;
              }
            self (self, a);
            self (self, b);
            return;
          }
        consume (tile, windows, memory_budget (bytes));
      };
    const int rows
        = bands && support.stage.resize
              ? std::max (
                    1, int (options.height
                            * std::min (1.,
                                        support.stage.resize->map.grid.scale)))
              : options.height;
    for (int y = 0; y < region.height;)
      {
        const auto height = std::min (rows, region.height - y);
        for (int x = 0; x < region.width;)
          {
            const auto width
                = bands ? region.width
                        : std::min (options.width, region.width - x);
            render (render, { region.x + x, region.y + y, width, height });
            x += width;
          }
        y += height;
      }
  }

  // stop at the requested side of the instance, even for a selection
  // outside the displayed region. disabled steps may still require working RGB
  image_buffer
  input (const prepared_render &plan, std::size_t i, pixel_rect region,
         bool before = true,
         measurement_space space = measurement_space::input_rgb)
  {
    auto prefix = plan.stages.back ();
    const auto &step = prefix.steps[i];
    const auto format = before ? step.input : step.output;
    prefix.frame = step.frame;
    if (!before)
      prefix.frame.bounds = next (step.change.bounds);
    const bool working
        = space != measurement_space::input_rgb
          || step.index >= prefix.image.working_start ()
          || (!step.apply && prefix.image.needs_working (step.index));
    prefix.steps.erase (prefix.steps.begin () + i + !before,
                        prefix.steps.end ());
    prefix.output.reset ();
    if (prefix.resize && i < prefix.resize->before)
      prefix.resize.reset ();
    for (auto &s : prefix.steps)
      s.reading = reading_domain::none;
    const footprint support (prefix);
    const render_options local{ .region = region,
                                .grid = support.grid (),
                                .filters = plan.request->options.filters };
    auto pixels = budget.allocate (region, format, local.grid, stop);
    tiles (support, local,
           [&] (pixel_rect tile, const auto &windows,
                const memory_budget &scratch)
             {
               auto in = prepare_input (prefix, original, windows);
               in.guides = options.guides;
               const auto result = evaluate_prefix (plan, prefix, in, working,
                                                    options.device, scratch);
               count (result.stats, false);
               stats.max_input_pixels = std::max (
                   stats.max_input_pixels, _pixels (windows[support.start]));
               _copy (result.pixels.crop (tile), pixels);
             });
    return pixels;
  }

  stage_pixels
  bands (const prepared_render &plan, std::size_t end)
  {
    const auto &stage = plan.stages.back ();
    const auto &step = stage.steps[end];
    const pixel_rect frame = step.frame.bounds;
    auto prefix = stage;
    prefix.frame = step.frame;
    prefix.frame.before_scan = true;
    prefix.steps.erase (prefix.steps.begin () + end, prefix.steps.end ());
    const footprint support (prefix);
    auto local = plan.request->options;
    local.region = frame;
    local.grid = support.grid ();
    std::optional<stage_pixels> assembled;
    const auto allocate = [&] (const image_buffer &part)
      { return budget.allocate (frame, part.format (), part.grid (), stop); };
    tiles (support, local,
           [&] (pixel_rect band, const auto &windows,
                const memory_budget &scratch)
             {
               auto in = prepare_input (stage, original, windows);
               in.guides = options.guides;
               auto [part, device] = evaluate_band (plan, in, end, scratch);
               count (device, false);
               if (device.retry_code)
                 throw device_chain::failure{ device.retry_code };
               if (!assembled)
                 {
                   stage_pixels values{ allocate (part.current),
                                        std::move (part.results) };
                   values.output = part.output;
                   for (const auto &[id, mask] : part.masks)
                     values.masks.emplace (id, allocate (mask));
                   assembled = std::move (values);
                 }
               _copy (part.current.crop (band), assembled->current);
               for (const auto &[id, mask] : part.masks)
                 _copy (mask.crop (band), assembled->masks.at (id));
               const auto append = [&] (auto &target, const auto &source)
                 {
                   if (source)
                     {
                       if (!target)
                         target = allocate (*source);
                       _copy (source->crop (band), *target);
                     }
                 };
               for (const auto &[id, plane] : part.planes)
                 append (assembled->planes[id], plane);
               append (assembled->detail, part.detail);
               append (assembled->selection, part.selection);
               append (assembled->channel, part.channel);
               append (assembled->gamut, part.gamut);
               stats.max_input_pixels = std::max (
                   stats.max_input_pixels, _pixels (windows[support.start]));
             });
    return std::move (*assembled);
  }

  evaluated_image
  ordered (prepared_render &plan, std::size_t first,
           const decode_admission &admit)
  {
    auto &stage = plan.stages.back ();
    const auto &settings = plan.request->options;
    for (auto &step : std::span (stage.steps).first (first))
      step.frame.before_scan = true;
    // a cropped raster can retain its native allocation. after the cut,
    // even a pinned plane may survive through final collection
    for (std::size_t i = stage.retained ? stage.retained->step : 0;
         i < stage.steps.size (); ++i)
      {
        const auto &step = stage.steps[i];
        if (step.frame.raster)
          admit (_pixels (step.frame.bounds) * sizeof (float));
        if (i >= first)
          for (auto id : step.produce)
            {
              const auto &mask = stage.image->masks.at (id);
              if (mask.enabled
                  && std::holds_alternative<asset_id> (mask.value))
                admit (std::max (_pixels (step.frame.bounds),
                                 _pixels (step.change.bounds))
                       * sizeof (float));
            }
      }
    const auto assemble = [&]
      {
        if (options.device != backend::cpu)
          {
            plan.device = options.device;
            try
              {
                return bands (plan, first);
              }
            catch (const std::bad_alloc &)
              {
                stats.retry_code = halide_error_code_out_of_memory;
              }
            catch (const device_chain::failure &failure)
              {
                stats.retry_code = failure.code;
              }
            // never diffuse across a mixture of host and device prefixes
            plan.device = options.device = backend::cpu;
          }
        return bands (plan, first);
      };
    auto assembled = assemble ();
    const footprint suffix (stage, first);
    const auto bytes = suffix.remaining (settings);
    const auto input = [&] (const prepared_stage &)
      {
        return render_input{ assembled.current, first,     {}, true,
                             options.guides,    &assembled };
      };
    auto rendered = evaluate (plan, input, settings.region, budget, bytes);
    count (rendered.stats);
    return std::move (rendered.pixels);
  }

  // check the peak before allocating the temporary RGB domain. the prefix
  // tiles release their scratch before the reduction needs its own
  std::size_t
  reduction_bytes (std::size_t area, std::size_t host)
  {
    const auto peak
        = operation_memory{ 4 * sizeof (float), host }.bytes (area);
    if (options.device != backend::cpu)
      {
        try
          {
            if (peak > SIZE_MAX / 2)
              throw std::bad_alloc ();
            const auto held = budget.reserve (2 * peak, stop);
            return host + peak;
          }
        catch (const std::bad_alloc &)
          {
            options.device = backend::cpu;
            stats.retry_code = halide_error_code_out_of_memory;
          }
      }
    const auto held = budget.reserve (peak, stop);
    return host;
  }

  void
  report (prepared_render &plan, std::size_t i)
  {
    auto &stage = plan.stages.back ();
    auto &step = stage.steps[i];
    const auto pixels = input (plan, i, step.frame.bounds);
    const auto scratch = budget.reserve (_report_scratch (step), stop);
    auto context = context_of (plan, stage, step, step.change.bounds);
    context.guides = options.guides;
    const auto read = report_for (step.op.spec->name);
    auto result = run_device (
        options.device, budget, stop,
        [&] (device_chain &chain)
          {
            const auto samples
                = step.op.spec->model == color_model::lab
                      ? rgb_to_lab (chain, pixels, context.working)
                      : pixels;
            return read (chain, samples, step.op.settings, context);
          });
    count (result.stats, false);
    stage.readings.emplace (stage.image->stack[step.index].id,
                            std::move (result.pixels));
    step.reading = reading_domain::none;
  }

  void
  resolve (prepared_render &plan, std::size_t start,
           const decode_admission &admit)
  {
    auto &stage = plan.stages.back ();
    for (std::size_t i = start; i < stage.steps.size (); ++i)
      {
        auto &step = stage.steps[i];
        if (step.measures_input ())
          report (plan, i);
        const auto &analysis = step.op.spec->analysis;
        if (!step.candidate || !analysis)
          continue;
        const auto cost = analysis (step.op.settings, step.frame);
        if (!cost)
          continue;
        const auto area = _pixels (step.frame.bounds);
        admit (cost->retained_bytes);
        const auto bytes = reduction_bytes (area, cost->scratch.bytes (area));
        const auto pixels = input (plan, i, step.frame.bounds);
        const auto scratch = budget.reserve (bytes, stop);
        const auto resolve = resolver_for (step.op.spec->name);
        const auto context
            = context_of (plan, stage, step, step.change.bounds);
        auto result
            = run_device (options.device, memory_budget (bytes), stop,
                          [&] (device_chain &chain)
                            {
                              return resolve (rgb_domain{ chain, pixels },
                                              step.op.settings, context);
                            });
        count (result.stats, false);
        step.op.settings = std::move (result.pixels);
      }
  }

  observation
  observe (const prepared_render &plan, std::size_t i,
           const measurement_request &m)
  {
    const auto &step = plan.stages.back ().steps[i];
    if ((m.before ? step.input : step.output).model != color_model::rgb)
      throw std::invalid_argument (
          "measurement requires three color channels");
    const pixel_rect frame = m.before ? pixel_rect (step.frame.bounds)
                                      : pixel_rect (step.change.bounds);
    auto region = m.region;
    auto sample = region;
    const auto &settings = plan.request->options;
    const bool resize = m.grid == measurement_grid::preview
                        && settings.grid != sample_grid{ step.frame.scale };
    if (m.kind == measurement_kind::range)
      {
        if (region == pixel_rect{})
          region = frame;
        else if (const auto overlap = intersection (frame, region))
          region = *overlap;
        else
          {
            auto empty = m;
            empty.region = {};
            return {
              empty, step.input, { step.frame.scale }, measured_range{}
            };
          }
      }
    else if (resize)
      {
        const grid_map map (frame, 1, settings.grid);
        sample = picker_window (m, map.bounds ());
        region
            = map.required (sample, sampling_radius (settings.filters.scaling,
                                                     settings.grid.scale))
                  .value ();
      }
    else
      region = picker_window (m, frame);
    const auto pixels = input (plan, i, region, m.before, m.space);
    // picker_summary has four accumulators per channel and row, range
    // has one min/max pair per column. chain arrays have their own claims
    auto bytes = m.kind == measurement_kind::picker
                     ? std::size_t (m.region.height) * 12 * sizeof (float)
                     : std::size_t (region.width) * 2 * sizeof (float);
    if (resize)
      bytes = _resample_scratch (region, sample, settings, bytes);
    const auto scratch = budget.reserve (bytes, stop);
    const auto result = run_device (
        options.device, budget, stop,
        [&] (device_chain &chain)
          {
            return observe_pixels (chain, *plan.request, pixels, m, {}, frame);
          });
    count (result.stats, false);
    return result.pixels;
  }
};

evaluated_image
_render (prepared_photo &photo, const decoded_image &original,
         const memory_budget &budget, tile_options &options,
         std::stop_token stop)
{
  const auto &request = photo.plan.request;
  const auto &settings = request->options;
  const auto region = settings.region;
  const auto &probe = photo.plan.probe;
  const bool sensor = probe && probe->input.role == channel_role::sensor;
  const auto full
      = sensor ? pixel_rect (probe->frame.bounds)
               : photo_bounds (*request->closure.root, original, settings);
  if (probe
      && (region != full
          || (sensor ? settings.grid != sample_grid{} : probe->moves ())))
    throw std::invalid_argument (
        "analysis requires the complete operation input");
  if (intersection (region, full) != region)
    throw std::invalid_argument ("tile region outside photograph");

  std::vector<memory_budget::claim> pending;
  const auto admit = [&] (std::size_t bytes)
    { pending.push_back (budget.reserve (bytes, stop)); };
  const auto &stage = photo.plan.stages.back ();
  tile_job job{ original, budget, options, stop };
  auto &stats = job.stats;
  const footprint support (stage);
  const auto local = [] (const measurement_request &m)
    {
      return m.through
             && (m.kind == measurement_kind::picker
                 || m.kind == measurement_kind::range)
             && m.space != measurement_space::delivery
             && m.space != measurement_space::proof;
    };
  const bool whole
      = options.serial || support.whole || photo.plan.stages.size () != 1
        || (!settings.measurements.empty ()
            && (stage.output
                || !std::ranges::all_of (settings.measurements, local)));
  if (!whole)
    job.resolve (photo.plan, support.start, admit);
  std::optional<evaluated_image> scanned;
  const auto needs_frame = [] (const prepared_step &step)
    {
      return step.measures_input ()
             || (step.candidate && step.op.spec->analysis);
    };
  if (!options.serial && support.ordered && photo.plan.stages.size () == 1
      && !probe && settings.measurements.empty ()
      && (!stage.output || *stage.output <= *support.ordered)
      && (!stage.resize || stage.resize->before <= *support.ordered)
      && stage.steps[*support.ordered].index >= stage.image.working_start ()
      && std::ranges::none_of (std::span (stage.steps).subspan (support.start),
                               needs_frame)
      && std::ranges::none_of (
          std::span (stage.steps).subspan (*support.ordered),
          [] (const auto &s) { return s.raster_grid.has_value (); }))
    scanned = job.ordered (photo.plan, *support.ordered, admit);
  const bool mask = settings.format.role == channel_role::coverage;
  const auto format
      = sensor ? probe->input
        : probe && probe->op.spec->model == color_model::lab
            ? sample_format{ color_model::lab, channel_role::alpha }
        : settings.format.model == color_model::cmyk
                || settings.format.model == color_model::xyz
            ? sample_format{ color_model::rgb, channel_role::alpha }
            : settings.format;
  const auto allocate = [&] (sample_format f)
    { return budget.allocate (region, f, settings.grid, stop); };
  const sample_format scalar{ color_model::none, channel_role::coverage };
  evaluated_image result{ allocate (format), {} };
  if (stage.output && request->warns_output () && !mask)
    result.gamut = allocate ({ color_model::none, channel_role::gamut });
  if (settings.channel)
    result.channel = allocate (scalar);
  if (settings.all_masks)
    for (const auto &step : stage.steps)
      if (step.publish_mask)
        result.masks.emplace (stage.image->stack[step.index].id,
                              allocate (scalar));
  if (settings.plane || settings.mask_view ())
    result.plane = mask ? result.pixels : allocate (scalar);
  if (settings.detail && original.facts.raw ())
    result.detail = allocate (scalar);

  const auto collect = [&] (const evaluated_image &part, pixel_rect source)
    {
      check_canceled (stop);
      result.output = part.output;
      // every tile has the same resolved settings and sensor prefix
      if (!stats.tiles)
        result.readings = part.readings;
      _copy (part.pixels, result.pixels);
      // a raster producer can have no source, on every tile
      if (!stats.tiles)
        std::erase_if (result.masks, [&] (const auto &entry)
                         { return !part.masks.contains (entry.first); });
      for (auto &[id, mask] : result.masks)
        _copy (part.masks.at (id), mask);
      if (!part.plane)
        result.plane.reset ();
      else if (!mask)
        _copy (*part.plane, *result.plane);
      if (part.gamut)
        _copy (*part.gamut, *result.gamut);
      if (part.channel)
        _copy (*part.channel, *result.channel);
      if (part.detail)
        _copy (*part.detail, *result.detail);
      ++stats.tiles;
      stats.max_input_pixels
          = std::max (stats.max_input_pixels, _pixels (source));
    };

  if (scanned)
    {
      stats.whole_frame = true;
      collect (*scanned, stage.steps[*support.ordered].frame.bounds);
    }
  else if (whole)
    {
      // scan-ordered operators, secondary renders and offscreen sampling must
      // complete in their original order. never restart a scan at a tile
      // boundary.
      stats.whole_frame = true;
      std::map<instance_id, memory_budget::claim> reports;
      const auto table = [] (const measurement_request &m) -> std::size_t
        {
          if (m.kind == measurement_kind::waveform)
            return m.region.width * column;
          return m.kind == measurement_kind::histogram ? column : 0;
        };
      const auto range_bytes = [&] (const measurement_request &m)
        {
          const auto step = std::ranges::find_if (
              stage.steps, [&] (const auto &s)
                { return stage.image->stack[s.index].id == m.through; });
          const int width = m.region == pixel_rect{} ? step->frame.bounds.width
                                                     : m.region.width;
          // one pair per source column and the final pair
          return (std::size_t (width) + 1) * 2 * sizeof (float);
        };
      std::size_t host = 0, device = 0;
      for (std::size_t i = support.start; i < stage.steps.size (); ++i)
        {
          const auto &s = stage.steps[i];
          for (const auto index : s.measurements)
            {
              const auto &m = settings.measurements[index];
              if (m.grid == measurement_grid::preview
                  && (!stage.output || i < *stage.output)
                  && settings.grid != sample_grid{})
                {
                  const auto source = m.before ? pixel_rect (s.frame.bounds)
                                               : pixel_rect (s.change.bounds);
                  const grid_map map (source, 1, settings.grid);
                  const auto output = picker_window (m, map.bounds ());
                  host = _resample_scratch (source, output, settings, host);
                  device
                      = _resample_scratch (source, output, settings, device);
                }
            }
          if (s.measures_input ())
            {
              host += _report_scratch (s);
              device += _report_scratch (s) + column;
              reports.emplace (stage.image->stack[s.index].id,
                               budget.reserve (column, stop));
            }
        }
      for (const auto &s : photo.plan.stages)
        {
          const footprint f (s);
          const auto bytes = f.scratch (
              f.frames (), &s == &stage ? full : pixel_rect (s.frame.bounds),
              settings);
          host += bytes;
          if (options.device != backend::cpu)
            device
                += f.on_device (bytes, photo.source (s), f.frames ()[f.start]);
        }
      if (options.device != backend::cpu)
        for (const auto &m : settings.measurements)
          device += m.kind == measurement_kind::range ? range_bytes (m)
                                                      : table (m);
      try
        {
          if (options.device != backend::cpu)
            {
              admit (device);
              photo.plan.device = options.device;
            }
        }
      catch (const std::bad_alloc &)
        {
          stats.retry_code = halide_error_code_out_of_memory;
        }
      if (photo.plan.device == backend::cpu)
        admit (host);
      std::vector<memory_budget::claim> readings;
      for (const auto &m : settings.measurements)
        {
          const auto height = std::size_t (m.region.height);
          if (m.kind == measurement_kind::picker)
            admit ((height * 3 * 4 + 9) * sizeof (float));
          else if (m.kind == measurement_kind::range)
            admit (range_bytes (m));
          else
            {
              if (m.kind == measurement_kind::histogram)
                admit ((height + 63) / 64 * column);
              readings.push_back (budget.reserve (table (m), stop));
            }
        }
      auto rendered = evaluate_photo (
          photo,
          memory_budget (photo.plan.device == backend::cpu ? SIZE_MAX
                                                           : device),
          options.guides);
      job.count (rendered.stats);
      auto &image = rendered.pixels;
      collect (image, support.frames ()[support.start]);
      for (auto &[id, report] : result.readings)
        if (report.is<scope_counts> ())
          {
            auto scope = report.as<scope_counts> ();
            scope.hold (std::move (reports.at (id)));
            report = typed_settings (std::move (scope));
          }
      result.observations = std::move (image.observations);
      auto held = readings.begin ();
      for (auto &reading : result.observations)
        if (auto *scope = std::get_if<scope_counts> (&reading.values))
          scope->hold (std::move (*held++));
    }
  else
    {
      photo.plan.device = options.device;
      for (const auto &m : settings.measurements)
        {
          const auto it = std::ranges::find_if (
              stage.steps, [&] (const auto &step)
                { return stage.image->stack[step.index].id == m.through; });
          result.observations.push_back (
              job.observe (photo.plan, it - stage.steps.begin (), m));
        }
      job.tiles (support, settings,
                 [&] (pixel_rect tile, const auto &windows,
                      const memory_budget &scratch)
                   {
                     const auto rendered = evaluate (
                         photo.plan,
                         [&] (const prepared_stage &s)
                           {
                             auto input = prepare_input (s, original, windows);
                             input.observe = false;
                             input.guides = options.guides;
                             return input;
                           },
                         tile, scratch);
                     job.count (rendered.stats);
                     collect (rendered.pixels, windows[support.start]);
                   });
    }
  check_canceled (stop);
  if (options.stats)
    *options.stats = stats;
  return result;
}

auto
_with_photo (const request_ptr &request, const decoded_image &original,
             const memory_budget &work, tile_options options,
             std::stop_token stop, bool before, const auto &finish)
{
  check_canceled (stop);
  if (options.width <= 0 || options.height <= 0)
    throw std::invalid_argument ("invalid tile size");
  std::vector<memory_budget::claim> pending, reductions;
  auto photo = prepare_photo (
      request, original, [&] (std::size_t bytes)
        { pending.push_back (work.reserve (bytes, stop)); },
      [&] (std::size_t bytes)
        { reductions.push_back (work.reserve (bytes, stop)); }, stop, before);
  reductions.clear ();
  auto result = _render (photo, original, work, options, stop);
  return finish (photo.plan, work, std::move (result));
}
}

typed_settings
analyze_tiled (request_ptr request, const decoded_image &original,
               const input_analysis &reduce, const memory_budget &budget,
               tile_options options, std::stop_token stop)
{
  const auto &settings = request->options;
  if (!settings.through || settings.view || settings.channel || settings.plane
      || !settings.measurements.empty () || settings.resize_early
      || settings.format.model != color_model::rgb)
    throw std::invalid_argument ("invalid input analysis");
  const auto analyze
      = [&] (const prepared_render &plan, const memory_budget &work,
             const evaluated_image &image)
    {
      const auto &probe = *plan.probe;
      const auto &input = image.pixels;
      auto context
          = context_of (plan, plan.stages.back (), probe, input.bounds ());
      context.frame.native = context.frame.bounds;
      context.frame.bounds = tag<space::input> (input.bounds ());
      context.frame.scale = input.grid ().scale;
      auto result = run_device (
          options.device, work, stop, [&] (device_chain &chain)
            { return reduce (chain, input, probe.op, context, work, stop); });
      if (options.stats)
        {
          options.stats->submitted += result.stats.submitted;
          options.stats->uploaded += result.stats.uploaded;
          options.stats->downloaded += result.stats.downloaded;
          if (result.stats.retry_code)
            options.stats->retry_code = result.stats.retry_code;
        }
      check_canceled (stop);
      return std::move (result.pixels);
    };
  return budget.evaluate (
      [&] (const memory_budget &work)
        {
          return _with_photo (request, original, work, options, stop, true,
                              analyze);
        },
      stop);
}

evaluated_image
render_tiles (const request_ptr &request, const decoded_image &original,
              const memory_budget &work, tile_options options,
              std::stop_token stop)
{
  return _with_photo (request, original, work, options, stop, false,
                      [] (const prepared_render &, const memory_budget &,
                          evaluated_image result) { return result; });
}

evaluated_image
evaluate_tiled (request_ptr request, const decoded_image &original,
                const memory_budget &budget, tile_options options,
                std::stop_token stop)
{
  return budget.evaluate (
      [&] (const memory_budget &work)
        { return render_tiles (request, original, work, options, stop); },
      stop);
}
}
