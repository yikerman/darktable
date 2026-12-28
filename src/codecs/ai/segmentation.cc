/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/segmentation.hpp"
#include "core/work_queue.h"
#include "dt_hl_ai_classify_cpu.h"
#include "dt_hl_ai_decode_cpu.h"
#include "dt_hl_ai_encode_cpu.h"
#include "dt_hl_ai_guide_cpu.h"
#include "dt_hl_ai_keep_cpu.h"
#include "dt_hl_ai_native_cpu.h"
#include "dt_hl_mask_range_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <numeric>

namespace dt::ai
{
namespace
{
session
_open (const inference &network, const image_buffer &image,
       std::stop_token stop)
{
  check_canceled (stop);
  const auto &model = network.package;
  if (model.task != "mask"
      || (model.arch != "sam" && model.arch != "sam2"
          && model.arch != "segnext")
      || image.format ().model != color_model::rgb)
    throw std::invalid_argument (_ ("expected an RGB image and object model"));
  return network.open ("decoder", true);
}
}

segmentation::segmentation (const inference &network,
                            const image_buffer &image, std::stop_token stop)
    : files (network.package.files), area (image.bounds ()),
      sam (network.package.arch != "segnext"),
      size (network.package.input_size),
      scale (float (size) / std::max (area.width, area.height)),
      decoder (_open (network, image, stop)),
      rgb (sample_buffer<std::uint8_t>::allocate (area, image.format ()))
{
  check_canceled (stop);
  auto encoder = network.open ("encoder");
  const auto encoded = encoder.outputs (), ports = decoder.inputs ();
  const auto count = encoded.size ();
  if (!count || ports.size () != count + (sam ? 4 : 3)
      || decoder.outputs ().size () < std::size_t (sam ? 2 : 1))
    throw std::invalid_argument (_ ("incompatible object model"));
  const auto &prior = ports[count + 2].shape;
  if (prior.size () != 4 || prior[2] != prior[3] || prior[2] > 8192)
    throw std::invalid_argument (_ ("invalid previous mask dimensions"));
  const int n = size;
  const int feedback = prior[2] > 0 ? int (prior[2]) : sam ? 256 : n;
  tensor input{ { 1, 3, n, n }, std::vector<float> (3 * n * n) };
  Halide::Runtime::Buffer<float, 3> chw (
      std::get<std::vector<float>> (input.values).data (), n, n, 3);
  if (dt_hl_ai_guide_cpu (image.raw (), rgb.raw ())
      || dt_hl_ai_encode_cpu (rgb.raw (), scale, sam, chw.raw_buffer ()))
    throw std::runtime_error (_ ("object preprocessing failed"));
  auto result = encoder.run ({ &input, 1 }, stop);
  args.resize (ports.size ());
  std::vector<std::size_t> remaining (count);
  std::iota (remaining.begin (), remaining.end (), 0);
  for (std::size_t i = 0; i < count; ++i)
    {
      const auto &name = ports[i].name;
      const auto score = [&] (std::size_t j)
        {
          const auto &source = encoded[j].name;
          if (source == name)
            return 2;
          return int (source.contains (name) || name.contains (source));
        };
      auto slot = std::ranges::max_element (remaining, {}, score);
      args[i] = std::move (result[*slot]);
      remaining.erase (slot);
    }
  args[count + 2] = { { 1, 1, feedback, feedback },
                      std::vector<float> (feedback * feedback) };
}

bool
segmentation::matches (const model &network) const
{
  return std::ranges::equal (files, network.files,
                             [] (const auto &a, const auto &b)
                               {
                                 return a.first == b.first
                                        && a.second.path == b.second.path
                                        && a.second.expected
                                               == b.second.expected;
                               });
}

namespace
{
using map = Halide::Runtime::Buffer<std::int32_t, 2>;
constexpr int core = 3;

std::optional<pixel_point>
_peak (const map &cells, std::span<const prompt> points, std::stop_token stop)
{
  // the nearest background site in each column gives one parabola
  // per column. the lower envelope gives the exact nearest site in a row
  const int w = cells.width (), h = cells.height ();
  std::vector<int> vertical (w * h);
  for (int i = 0; i < w * h; ++i)
    if (cells.data ()[i] >= 2)
      vertical[i] = i < w ? w + h : vertical[i - w] + 1;
  for (int i = w * (h - 1) - 1; i >= 0; --i)
    vertical[i] = std::min (vertical[i], vertical[i + w] + 1);

  auto square = [] (auto x) { return x * x; };
  std::vector<int> sites (w), starts (w);
  int best = 16;
  std::optional<pixel_point> peak;
  for (int y = 0; y < h; ++y)
    {
      check_canceled (stop);
      auto cost = [&] (int x)
        { return square (std::min (vertical[y * w + x], w + h)); };
      int last = 0;
      for (int x = 1; x < w; ++x)
        {
          int first;
          for (;;)
            {
              const auto k = sites[last];
              const auto difference
                  = square (x) + cost (x) - square (k) - cost (k);
              first
                  = int (std::floor (double (difference) / (2 * (x - k)))) + 1;
              if (last == 0 || first > starts[last])
                break;
              --last;
            }
          sites[++last] = x;
          starts[last] = first;
        }
      int site = 0;
      for (int x = 0; x < w; ++x)
        {
          while (site < last && starts[site + 1] <= x)
            ++site;
          int k = sites[site], distance = square (x - k) + cost (k);
          if (distance <= best)
            continue;
          if (std::ranges::any_of (
                  points,
                  [&] (const prompt &p)
                    {
                      return p.include
                             && square (x - p.point.x) + square (y - p.point.y)
                                    < 64;
                    }))
            continue;
          best = distance;
          peak = pixel_point{ double (x), double (y) };
        }
    }
  return peak;
}

using summary = Halide::Runtime::Buffer<std::int32_t, 1>;

std::optional<pixel_rect>
_box (const summary &stats, int w, int h)
{
  int x0 = stats (0), y0 = stats (1), x1 = stats (2), y1 = stats (3);
  if (x1 < 0)
    return {};
  const auto dx = (x1 - x0) / 20 + 1, dy = (y1 - y0) / 20 + 1;
  x0 = std::max (0, x0 - dx);
  y0 = std::max (0, y0 - dy);
  return pixel_rect{ x0, y0, std::min (w - 1, x1 + dx) - x0 + 1,
                     std::min (h - 1, y1 + dy) - y0 + 1 };
}

image_buffer
_seeded (map &cells, const image_buffer &coverage,
         std::span<const prompt> points, std::stop_token stop)
{
  const int w = cells.width (), h = cells.height ();
  auto *ids = cells.data ();
  std::vector<std::uint8_t> keep (core + 1);
  std::vector<int> queue;
  auto grow = [&] (bool edges)
    {
      for (std::size_t i = 0; i < queue.size (); ++i)
        {
          if (i % 65536 == 0)
            check_canceled (stop);
          const int p = queue[i];
          auto visit = [&] (int n)
            {
              if (edges ? ids[n] > 0 && ids[n] < core : ids[n] == core)
                {
                  ids[n] = ids[p];
                  queue.push_back (n);
                }
            };
          if (p >= w)
            visit (p - w);
          if (p < w * (h - 1))
            visit (p + w);
          if (p % w)
            visit (p - 1);
          if (p % w < w - 1)
            visit (p + 1);
        }
    };

  int best = 0;
  std::size_t largest = 0;
  for (int i = 0; i < w * h; ++i)
    if (ids[i] == core)
      {
        // preserve the reference's component limit
        // (src/develop/masks/object.c:604)
        if (keep.size () > core + INT16_MAX)
          break;
        ids[i] = int (keep.size ());
        keep.push_back (0);
        queue.assign (1, i);
        grow (false);
        if (queue.size () > largest)
          {
            largest = queue.size ();
            best = ids[i];
          }
      }
  if (!best)
    return coverage;
  check_canceled (stop);
  // flood the fringe from all cores at once, in raster order for ties
  queue.clear ();
  for (int i = 0; i < w * h; ++i)
    if (ids[i] > core)
      queue.push_back (i);
  grow (true);
  bool any = false;
  for (auto &p : points)
    if (p.include)
      {
        const auto x = std::clamp (std::lrint (p.point.x), 0L, long (w - 1));
        const auto y = std::clamp (std::lrint (p.point.y), 0L, long (h - 1));
        const int id = ids[y * w + x];
        if (id > core)
          {
            keep[id] = 1;
            any = true;
          }
      }
  if (!any)
    keep[best] = 1;
  check_canceled (stop);
  Halide::Runtime::Buffer<std::uint8_t, 1> flags (keep.data (),
                                                  int (keep.size ()));
  auto result
      = image_buffer::allocate (coverage.bounds (), coverage.format ());
  if (dt_hl_ai_keep_cpu (coverage.raw (), cells.raw_buffer (),
                         flags.raw_buffer (), result.raw ()))
    throw std::runtime_error (_ ("object mask cleanup failed"));
  return result;
}
}

pinned_asset
object_raster (const image_buffer &coverage, pixel_rect native)
{
  if (coverage.bounds () == native)
    return encode_raster (coverage);
  auto result = image_buffer::allocate (native, coverage.format ());
  if (dt_hl_ai_native_cpu (coverage.raw (), result.raw ()))
    throw std::runtime_error (_ ("object mask resizing failed"));
  return encode_raster (result);
}

bool
selected (const image_buffer &coverage, float threshold)
{
  Halide::Runtime::Buffer<float, 1> range (4);
  if (dt_hl_mask_range_cpu (coverage.raw (), range.raw_buffer ()))
    throw std::runtime_error (_ ("object mask classification failed"));
  return range (1) > threshold;
}

image_buffer
segmentation::select (std::span<const prompt> points, refinement options,
                      std::stop_token stop)
{
  if (options.passes < 1 || options.passes > 3
      || !(options.threshold >= .3f && options.threshold <= .9f)
      || std::max (area.width, area.height) > 6144)
    throw std::invalid_argument (_ ("invalid object refinement settings"));
  auto coverage = decode (points, stop);
  auto hints = previous;
  std::optional<box_prompt> box;
  auto last = coverage;
  summary stats (6);
  for (int pass = 1;; ++pass)
    {
      check_canceled (stop);
      map cells (area.width, area.height);
      if (dt_hl_ai_classify_cpu (coverage.raw (), last.raw (),
                                 options.threshold, cells.raw_buffer (),
                                 stats.raw_buffer ()))
        throw std::runtime_error (_ ("object mask classification failed"));
      const bool converged
          = pass > 1 && stats (5) && float (stats (4)) / stats (5) > .99f;
      bool added = false;
      if (pass < options.passes && !converged)
        {
          if (auto peak = _peak (cells, hints, stop))
            {
              hints.push_back ({ *peak });
              added = true;
            }
          if (sam && !box)
            if (auto region = _box (stats, area.width, area.height))
              {
                box.emplace (*region, hints.size ());
                added = true;
              }
        }
      if (!added)
        return _seeded (cells, coverage, previous, stop);
      last = std::move (coverage);
      coverage = predict (hints, box, true, stop);
    }
}

image_buffer
segmentation::decode (std::span<const prompt> points, std::stop_token stop)
{
  check_canceled (stop);
  if (points.empty ())
    throw std::invalid_argument (_ ("expected object selection points"));
  std::vector<prompt> local (points.begin (), points.end ());
  for (auto &p : local)
    {
      p.point.x -= area.x;
      p.point.y -= area.y;
      if (!(p.point.x >= -.5 && p.point.x < area.width - .5 && p.point.y >= -.5
            && p.point.y < area.height - .5))
        throw std::invalid_argument (_ ("invalid object point"));
    }
  const bool refine = !previous.empty () && local.size () > previous.size ()
                      && std::ranges::starts_with (local, previous);
  auto result = predict (local, {}, refine, stop);
  previous = std::move (local);
  return result;
}

image_buffer
segmentation::predict (std::span<const prompt> points,
                       std::optional<box_prompt> box, bool refine,
                       std::stop_token stop)
{
  const auto b = area;
  const auto count = args.size () - (sam ? 4 : 3);
  std::vector<float> coords, labels;
  for (auto &p : points)
    {
      coords.push_back (float (p.point.x) * scale);
      coords.push_back (float (p.point.y) * scale);
      labels.push_back (p.include ? 1.f : 0.f);
    }
  if (sam)
    {
      if (box)
        {
          const auto &[r, pos] = *box;
          coords.insert (coords.begin () + 2 * pos,
                         { r.x * scale, r.y * scale,
                           (r.x + r.width - 1) * scale,
                           (r.y + r.height - 1) * scale });
          labels.insert (labels.begin () + pos, { 2, 3 });
        }
      coords.insert (coords.end (), { 0, 0 });
      labels.push_back (-1);
    }
  auto k = std::int64_t (labels.size ());
  args[count] = { { 1, k, 2 }, std::move (coords) };
  args[count + 1] = { { 1, k }, std::move (labels) };
  auto &prior = args[count + 2];
  auto &feedback = std::get<std::vector<float>> (prior.values);
  if (!refine)
    std::ranges::fill (feedback, 0.f);
  if (sam)
    args.back () = { { 1 }, std::vector{ float (refine) } };
  auto predictions = decoder.run (args, stop);
  auto &mask = predictions.front ();
  const auto &shape = mask.shape;
  if (shape.size () != 4 || shape[0] != 1 || shape[1] < 1
      || shape[2] != shape[3] || shape[2] < 1 || shape[2] > 8192)
    throw std::invalid_argument (_ ("invalid object mask dimensions"));
  std::size_t best = 0;
  if (sam)
    {
      const auto &scores
          = std::get<std::vector<float>> (predictions[1].values);
      if (std::ssize (scores) != shape[1])
        throw std::invalid_argument (_ ("invalid object mask scores"));
      best = std::ranges::max_element (scores) - scores.begin ();
    }
  const int width = int (shape[2]);
  auto *values = std::get<std::vector<float>> (mask.values).data ()
                 + best * width * width;
  Halide::Runtime::Buffer<float, 2> plane (values, width, width);
  auto coverage = image_buffer::allocate (
      b, { color_model::none, channel_role::coverage });
  if (dt_hl_ai_decode_cpu (plane.raw_buffer (), rgb.raw (),
                           scale * width / size, sam, coverage.raw ()))
    throw std::runtime_error (_ ("object mask resizing failed"));
  auto &selected = sam && predictions.size () > 2 ? predictions[2] : mask;
  const auto &dims = selected.shape;
  if (dims.size () != 4 || dims[0] != 1 || dims[1] != shape[1]
      || dims[2] != prior.shape[2] || dims[3] != prior.shape[3])
    throw std::invalid_argument (_ ("invalid previous mask dimensions"));
  check_canceled (stop);
  const auto &planes = std::get<std::vector<float>> (selected.values);
  std::copy_n (planes.begin () + best * feedback.size (), feedback.size (),
               feedback.begin ());
  return coverage;
}

image_buffer
segment (const inference &network, const image_buffer &image,
         std::span<const prompt> points, std::stop_token stop)
{
  return segmentation (network, image, stop).decode (points, stop);
}
}
