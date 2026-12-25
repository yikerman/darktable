/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/tiles.h"
#include "dt_hl_copy_window_cpu.h"
#include "ops/demosaic/process.h"
#include "runtime/support.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

namespace dt
{
namespace
{
std::size_t
_pixels (pixel_rect r)
{
  return std::size_t (r.width) * r.height;
}

std::size_t
_largest (const std::vector<pixel_rect> &windows)
{
  return std::ranges::max (windows | std::views::transform (_pixels));
}

struct footprint
{
  const prepared_stage &stage;
  struct domain
  {
    pixel_rect bounds;
    sample_grid grid;
    int mask_radius = 0;
  };
  std::vector<domain>
      domains; // before each step, then before final resampling
  std::size_t first = 0;
  bool whole = false;
  std::size_t planes = 0, reframed = 0;
  std::size_t mask_scratch = 0, mask_tables = 0;
  bool detail = false;
  demosaic_reach reconstruction{};

  footprint (const prepared_stage &stage, const decoded_image &original)
      : stage (stage)
  {
    const auto &facts = original.facts;
    const bool raw = facts.mosaic ();
    auto frame
        = raw ? grid_map (facts.active, facts.exif_orientation).bounds ()
              : original.rgb ().bounds ();
    auto grid = raw ? sample_grid{} : original.rgb ().grid ();
    for (const auto &step : stage.steps)
      {
        domains.push_back ({ frame, grid });
        if (step.input.role == channel_role::sensor)
          ++first;
        planes += step.produce.size ();
        const auto &p = stage.image->stack[step.index].params;
        const operation_frame in{ tag<space::input> (frame), grid.scale };
        // no tile is cheaper than the frame if one sample needs all of it
        if (step.candidate && step.input.role != channel_role::sensor)
          {
            const auto to = change_of_frame (p, in).bounds;
            whole |= frame.width * std::int64_t (frame.height) > 1
                     && required_input (p, in, { to.x, to.y, 1, 1 })
                            == in.bounds;
          }
        if (reframes (p) && step.apply)
          {
            frame = change_of_frame (p, in).bounds;
            grid = { grid.scale };
            ++reframed;
          }
        for (const auto id : step.produce)
          {
            const auto &part = stage.image->masks.at (id);
            if (!part.enabled)
              continue;
            const auto &r = part.refine;
            const int side = std::max (frame.width, frame.height);
            auto &radius = domains.back ().mask_radius;
            if (r.feather > 0)
              {
                radius = std::min<std::int64_t> (
                    side,
                    radius
                        + 2LL * feather_radius (r.feather, grid.scale, frame));
                // guided_filter.h materializes 13 moment planes, their
                // transposes and the coefficient means
                mask_scratch = std::max (mask_scratch, 64 * sizeof (float));
              }
            if (r.details != 0)
              {
                detail = true;
                radius = std::min<std::int64_t> (side, radius + 6LL);
                mask_scratch = std::max (mask_scratch, 4 * sizeof (float));
              }
            if (r.blur > 0)
              {
                whole = true;
                mask_scratch = std::max (mask_scratch, 10 * sizeof (float));
              }
            if (auto *s = std::get_if<stroke> (&part.value))
              mask_tables += 5 * sizeof (float) * stroke_vertices (*s, frame);
            if (auto *band = std::get_if<parametric> (&part.value))
              {
                mask_tables += DEVELOP_BLENDIF_PARAMETER_ITEMS
                               * DEVELOP_BLENDIF_SIZE * sizeof (float);
                if (band->component >= mask_channel::lab_l)
                  mask_scratch = std::max (mask_scratch, 4 * sizeof (float));
              }
          }
      }
    domains.push_back ({ frame, grid });
    if (first)
      {
        const auto &step = stage.steps[first - 1];
        const auto &d
            = stage.sensor
                  ? stage.sensor->method
                  : std::get<demosaic> (stage.image->stack[step.index].params);
        reconstruction = demosaic_support (d, detail);
        whole |= reconstruction.radius < 0;
        if (d.gain_map && facts.post_gain)
          mask_tables += 2 * sizeof (float) * facts.post_gain->values.size ();
      }
  }

  std::vector<pixel_rect>
  frames () const
  {
    std::vector<pixel_rect> result;
    for (const auto &d : domains)
      result.push_back (d.bounds);
    return result;
  }

  // the part of each domain that a window of the result depends on
  std::vector<pixel_rect>
  windows (pixel_rect wanted, const render_options &options) const
  {
    std::vector<pixel_rect> result (domains.size ());
    // preserve the sampling phase of the complete image. the tent broadens
    // for minification and the input window must enclose both edge taps.
    if (options.grid != domains.back ().grid)
      wanted = grid_map (domains.back ().bounds, 1, options.grid)
                   .required (wanted, std::max (1., 1. / options.grid.scale))
                   .value ();
    for (std::size_t i = stage.steps.size (); i > 0; --i)
      {
        const auto &step = stage.steps[i - 1];
        if (const int radius = domains[i - 1].mask_radius)
          wanted = grid_map (domains[i].bounds, 1)
                       .required ({ wanted.x - domains[i].bounds.x,
                                    wanted.y - domains[i].bounds.y,
                                    wanted.width, wanted.height },
                                  radius)
                       .value ();
        result[i] = wanted;
        if (i <= first)
          break;
        if (!step.candidate)
          continue;
        const auto &params = stage.image->stack[step.index].params;
        const auto &[frame, grid, radius] = domains[i - 1];
        if (step.apply || !reframes (params))
          wanted = required_input (params,
                                   { tag<space::input> (frame), grid.scale },
                                   tag<space::output> (wanted));
      }
    if (first)
      {
        const auto frame = domains.front ().bounds;
        const auto halo
            = reconstruction.radius + (options.detail && !detail ? 2 : 0);
        wanted = grid_map (frame, 1).required (wanted, halo).value ();
      }
    std::fill (result.begin (),
               result.begin () + std::max<std::size_t> (first, 1), wanted);
    return result;
  }

  std::size_t
  scratch (const std::vector<pixel_rect> &windows, pixel_rect output,
           const render_options &options) const
  {
    // conservative peak across the step loop: source, current, converted
    // input, candidate and converted output, plus scalar planes during
    // transport.
    const auto count = std::max (_largest (windows), _pixels (output));
    const auto lanes = 5 * 4 + 2 * (planes + 2);
    constexpr auto limit = std::numeric_limits<std::size_t>::max ();
    if (count > limit / sizeof (float) / lanes)
      throw std::bad_alloc ();
    auto bytes = count * sizeof (float) * lanes;
    if (mask_tables > limit - bytes
        || mask_scratch > (limit - bytes - mask_tables) / count)
      throw std::bad_alloc ();
    bytes += mask_tables + count * mask_scratch;
    if (count
        > limit / std::max<std::size_t> (1, reconstruction.bytes_per_pixel))
      throw std::bad_alloc ();
    std::size_t peak = count * reconstruction.bytes_per_pixel;
    for (std::size_t i = 0; i < stage.steps.size (); ++i)
      {
        const auto &step = stage.steps[i];
        if (auto *p = std::get_if<operation_values> (
                &stage.image->stack[step.index].params);
            p && step.candidate && step.input.role != channel_role::sensor)
          {
            const auto &d = domains[i];
            peak = std::max (peak,
                             operation_scratch (*p, count,
                                                { tag<space::input> (d.bounds),
                                                  d.grid.scale }));
          }
      }
    if (peak > limit - bytes)
      throw std::bad_alloc ();
    bytes += peak;
    if (options.grid != domains.back ().grid)
      {
        // geometry.cc computes both tap tables and the horizontal rows at root
        const auto pitch = std::ceil (2. / std::min (1., options.grid.scale));
        const auto extra = pitch * 8 * (double (output.width) + output.height)
                           + 16. * output.width * windows.back ().height;
        if (extra >= double (limit - bytes))
          throw std::bad_alloc ();
        bytes += std::size_t (extra);
      }
    return bytes;
  }
};

void
_copy (const image_buffer &tile, image_buffer &target)
{
  auto destination = target.crop (tile.bounds ());
  if (dt_hl_copy_window_cpu (tile.raw (), 0, 0, destination.raw ()))
    throw std::runtime_error ("tile assembly failed");
}
}

evaluated_image
evaluate_tiled (request_ptr request, const decoded_image &original,
                const memory_budget &budget, tile_options options,
                std::stop_token stop)
{
  check_canceled (stop);
  if (options.width <= 0 || options.height <= 0)
    throw std::invalid_argument ("invalid tile size");
  const auto &settings = request->options;
  const auto region = settings.region;
  const auto full = photo_bounds (*request->closure.root, original, settings);
  if (intersection (region, full) != region)
    throw std::invalid_argument ("tile region outside photograph");

  std::vector<memory_budget::claim> pending;
  const auto admit = [&] (std::size_t bytes)
    { pending.push_back (budget.reserve (bytes, stop)); };
  std::vector<memory_budget::claim> reductions;
  auto photo = prepare_photo (
      request, original, admit, [&] (std::size_t bytes)
        { reductions.push_back (budget.reserve (bytes, stop)); }, stop);
  reductions.clear ();
  const auto &stage = photo.plan.stages.back ();
  footprint support (stage, original);
  const bool mask = settings.format.role == channel_role::coverage;
  const auto format
      = settings.format.model == color_model::cmyk
            ? sample_format{ color_model::rgb, channel_role::alpha }
            : settings.format;
  const auto allocate = [&] (sample_format f)
    { return budget.allocate (region, f, settings.grid, stop); };
  const sample_format scalar{ color_model::none, channel_role::coverage };
  evaluated_image result{ allocate (format), {} };
  if (settings.plane)
    result.plane = mask ? result.pixels : allocate (scalar);
  if (settings.detail && support.first)
    result.detail = allocate (scalar);

  tile_stats stats;
  const auto collect = [&] (const evaluated_image &part, pixel_rect source)
    {
      check_canceled (stop);
      _copy (part.pixels, result.pixels);
      if (!part.plane)
        result.plane.reset ();
      else if (!mask)
        _copy (*part.plane, *result.plane);
      if (part.detail)
        _copy (*part.detail, *result.detail);
      ++stats.tiles;
      stats.max_input_pixels
          = std::max (stats.max_input_pixels, _pixels (source));
    };

  if (options.serial || support.whole || photo.plan.stages.size () != 1
      || !settings.measurements.empty () || settings.view)
    {
      // scan-ordered operators, secondary renders and offscreen sampling must
      // complete in their original order. never restart a scan at a tile
      // boundary.
      stats.whole_frame = true;
      for (const auto &s : photo.plan.stages)
        {
          const footprint f (s, photo.source (s));
          admit (f.scratch (f.frames (),
                            &s == &stage ? full : f.domains.back ().bounds,
                            settings));
        }
      std::vector<memory_budget::claim> readings;
      for (const auto &m : settings.measurements)
        {
          const auto height = std::size_t (m.region.height);
          if (m.kind == measurement_kind::picker)
            admit (height * 3 * 4 * sizeof (float));
          else
            {
              constexpr std::size_t column
                  = scope_counts::bins * 4 * sizeof (std::uint32_t);
              const auto histogram = m.kind == measurement_kind::histogram;
              if (histogram)
                admit ((height + 63) / 64 * column);
              readings.push_back (budget.reserve (
                  (histogram ? 1 : m.region.width) * column, stop));
            }
        }
      auto image = evaluate_photo (photo, budget.capacity ());
      collect (image, support.domains.front ().bounds);
      result.observations = std::move (image.observations);
      auto held = readings.begin ();
      for (auto &reading : result.observations)
        if (auto *scope = std::get_if<scope_counts> (&reading.values))
          {
            struct storage
            {
              memory_budget::claim memory;
              std::shared_ptr<const std::uint32_t[]> data;
            };
            auto owner = std::make_shared<storage> (*held++, scope->counts);
            scope->counts = { owner, owner->data.get () };
          }
    }
  else
    {
      photo.plan.device = options.device;
      const auto render = [&] (auto &self, pixel_rect tile) -> void
        {
          check_canceled (stop);
          const auto windows = support.windows (tile, settings);
          const auto source = windows.front ();
          memory_budget::claim scratch;
          auto bytes = support.scratch (windows, tile, settings);
          if (options.device != backend::cpu)
            {
              // a resident chain holds every submitted image and its private
              // device view until the last fence, including padded input spans
              const auto frames = 2 + stage.steps.size () * 4
                                  + support.planes * 2
                                  + support.reframed * (support.planes + 1);
              const auto pixels = _largest (windows);
              if (frames > SIZE_MAX / pixels / 32)
                throw std::bad_alloc ();
              bytes = std::max (bytes, pixels * frames * 32);
              if (stage.sensor)
                {
                  const auto span
                      = std::size_t (stage.sensor->pixels.row_stride ())
                        * sizeof (float)
                        * (original.facts.exif_orientation >= 5
                               ? source.width
                               : source.height);
                  if (span > SIZE_MAX - bytes)
                    throw std::bad_alloc ();
                  bytes += span;
                }
              else if (!support.first)
                {
                  const auto span = std::size_t (original.rgb ().row_stride ())
                                    * sizeof (float) * source.height;
                  if (span > SIZE_MAX - bytes)
                    throw std::bad_alloc ();
                  bytes += span;
                }
            }
          try
            {
              scratch = budget.reserve (bytes, stop);
            }
          catch (const std::bad_alloc &)
            {
              if (tile.width == 1 && tile.height == 1)
                throw;
              auto a = tile, b = tile;
              if (tile.width >= tile.height)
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
          device_stats sensor{ backend::cpu };
          auto input
              = prepare_input (stage, original, settings.detail, source,
                               { options.device, bytes, stop, &sensor });
          input.windows = windows;
          device_stats device{ backend::cpu };
          collect (evaluate_window (photo.plan, input, tile, &device, bytes),
                   source);
          stats.device_tiles += device.target != backend::cpu
                                || sensor.target != backend::cpu;
          for (const auto &pass : { sensor, device })
            {
              stats.submitted += pass.submitted;
              stats.uploaded += pass.uploaded;
              stats.downloaded += pass.downloaded;
              if (pass.retry_code)
                stats.retry_code = pass.retry_code;
            }
        };
      for (int y = 0; y < region.height;)
        {
          const auto height = std::min (options.height, region.height - y);
          for (int x = 0; x < region.width;)
            {
              const auto width = std::min (options.width, region.width - x);
              render (render, { region.x + x, region.y + y, width, height });
              x += width;
            }
          y += height;
        }
    }
  check_canceled (stop);
  if (options.stats)
    *options.stats = stats;
  return result;
}
}
