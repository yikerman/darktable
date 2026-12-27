/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/mask_resize.h"
#include "dt_hl_mask_bitmap_cpu.h"
#include "ir/masks/path.h"
#include "kernels/mask_offset.h"
#include "runtime/masks/draw.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <potracelib.h>
#include <stdexcept>

namespace dt::masks
{
namespace
{
struct box
{
  double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
  void
  include (mask_point k, pixel_rect bounds)
  {
    const auto x = double (k.x) * bounds.width,
               y = double (k.y) * bounds.height;
    x0 = std::min (x0, x);
    y0 = std::min (y0, y);
    x1 = std::max (x1, x);
    y1 = std::max (y1, y);
  }
};
}

double
path_extent (const stroke &path, pixel_rect bounds)
{
  box area;
  for (const auto &k : path.knots)
    area.include (k.point, bounds);
  return std::max ({ 1., area.x1 - area.x0, area.y1 - area.y0 });
}

trace_grid
grid (const stroke &path, pixel_rect bounds, double shift, int resolution)
{
  box area;
  for (const auto &k : path.knots)
    {
      area.include (k.point, bounds);
      if (k.in)
        area.include (*k.in, bounds);
      if (k.out)
        area.include (*k.out, bounds);
    }
  const auto width = std::max (1., area.x1 - area.x0),
             height = std::max (1., area.y1 - area.y0);
  // keep space outside the photograph for paths that grow through the edge
  const auto pad
      = std::abs (shift) + std::max (2., .02 * std::max (width, height));
  const auto scale
      = std::min (2., resolution / (std::max (width, height) + 2 * pad));
  const auto size = [&] (double d)
    { return std::max (1, int (std::lround ((d + 2 * pad) * scale))); };
  return { { 0, 0, size (width), size (height) },
           area.x0 - pad,
           area.y0 - pad,
           scale,
           bounds };
}

mask_point
trace_grid::normalized (pixel_point p) const
{
  return { float ((x + p.x / scale) / image.width),
           float ((y + p.y / scale) / image.height) };
}
stroke
trace_grid::project (stroke path) const
{
  auto map = [&] (mask_point &p)
    {
      p = { float ((double (p.x) * image.width - x) * scale / raster.width),
            float ((double (p.y) * image.height - y) * scale
                   / raster.height) };
    };
  for (auto &k : path.knots)
    {
      map (k.point);
      if (k.in)
        map (*k.in);
      if (k.out)
        map (*k.out);
      k.radius = 0;
    }
  return path;
}

image_buffer
offset_plane (device_chain &chain, const image_buffer &input, double shift)
{
  const auto radius
      = float (std::min (4096., std::max (.5, std::abs (shift))));
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::mask_offset, input, radius, int (shift > 0));
}

image_buffer
offset_plane (device_chain &chain, const stroke &path,
              const trace_grid &canvas, double shift)
{
  const auto filled = draw_shape (chain, canvas.project (path), canvas.raster,
                                  canvas.raster, {});
  return offset_plane (chain, filled, shift * canvas.scale);
}

namespace
{
using point = std::complex<double>;

outline
_flatten (const potrace_curve_t &curve)
{
  const auto at = [] (potrace_dpoint_t p) { return point{ p.x, p.y }; };
  point from = at (curve.c[curve.n - 1][2]);
  outline samples{ from };
  double next = 1;
  auto line = [&] (point to)
    {
      const auto d = std::abs (to - from);
      if (d > 0)
        while (next <= d)
          {
            samples.push_back (from + (to - from) * (next / d));
            next += 1;
          }
      next -= d;
      from = to;
    };
  for (int i = 0; i < curve.n; ++i)
    {
      const auto to = at (curve.c[i][2]), b = at (curve.c[i][1]);
      if (curve.tag[i] == POTRACE_CORNER)
        {
          line (b);
          line (to);
          continue;
        }
      const auto start = from, a = at (curve.c[i][0]);
      const int n = std::clamp (
          int (std::ceil (4
                          * (std::abs (a - start) + std::abs (b - a)
                             + std::abs (to - b)))),
          4, 16384);
      for (int k = 1; k <= n; ++k)
        {
          const double t = double (k) / n, u = 1 - t;
          line (u * u * u * start + 3 * u * u * t * a + 3 * u * t * t * b
                + t * t * t * to);
        }
    }
  if (samples.back () == samples.front ())
    samples.pop_back ();
  return samples;
}

auto
_vectorize (const image_buffer &plane, float threshold, int cleanup,
            double smoothing, bool below)
{
  const auto bounds = plane.bounds ();
  constexpr int bytes = sizeof (potrace_word);
  const int stride = (bounds.width + 8 * bytes - 1) / (8 * bytes);
  std::vector<potrace_word> words (std::size_t (stride) * bounds.height);
  Halide::Runtime::Buffer<std::uint8_t, 2> packed (
      std::bit_cast<std::uint8_t *> (words.data ()), stride * bytes,
      bounds.height);
  const int reverse
      = std::endian::native == std::endian::little ? bytes - 1 : 0;
  if (dt_hl_mask_bitmap_cpu (plane.raw (), reverse, threshold, below,
                             packed.raw_buffer ()))
    throw std::runtime_error ("mask bitmap packing failed");
  potrace_bitmap_t map{ bounds.width, bounds.height, stride, words.data () };
  std::unique_ptr<potrace_param_t, decltype (&potrace_param_free)> params (
      potrace_param_default (), potrace_param_free);
  if (!params)
    throw std::bad_alloc ();
  params->turdsize = cleanup;
  params->alphamax = smoothing;
  params->turnpolicy = POTRACE_TURNPOLICY_MINORITY;
  params->opticurve = 1;
  params->opttolerance = .8;
  std::unique_ptr<potrace_state_t, decltype (&potrace_state_free)> result (
      potrace_trace (params.get (), &map), potrace_state_free);
  if (!result || result->status != POTRACE_STATUS_OK)
    throw std::bad_alloc ();

  return result;
}

outline
_trace (const image_buffer &plane, bool smooth)
{
  auto result = _vectorize (plane, .5f, 2, smooth ? 1.3 : 0., false);
  // after a split keep the most detailed exterior, not the largest area.
  // a corner contributes two nodes (common/ras2vect.c:207-230)
  const potrace_curve_t *best = nullptr;
  int nodes = 0;
  for (auto *p = result->plist; p; p = p->next)
    if (p->sign == '+')
      {
        const int count
            = p->curve.n
              + std::count (p->curve.tag, p->curve.tag + p->curve.n,
                            POTRACE_CORNER);
        if (count > nodes)
          {
            nodes = count;
            best = &p->curve;
          }
      }
  return best && nodes >= 2 ? _flatten (*best) : outline{};
}
}

std::vector<contour>
trace_coverage (const image_buffer &plane, float threshold, int cleanup,
                double smoothing, float feather, bool below)
{
  if (!(threshold >= .3f && threshold <= .9f && cleanup >= 0 && cleanup <= 100
        && smoothing >= 0 && smoothing <= 1.3 && feather >= .0005f
        && feather <= 1))
    throw std::invalid_argument ("invalid object mask tracing settings");
  auto result = _vectorize (plane, threshold, cleanup, smoothing, below);
  const auto bounds = plane.bounds ();
  auto normalize = [&] (potrace_dpoint_t p)
    {
      return mask_point{ float (p.x / bounds.width),
                         float (p.y / bounds.height) };
    };
  std::vector<contour> contours;
  for (auto *p = result->plist; p; p = p->next)
    {
      auto &curve = p->curve;
      stroke path{ .knots = {}, .closed = true };
      for (int i = 0; i < curve.n; ++i)
        {
          const auto *node = curve.c[i];
          if (curve.tag[i] == POTRACE_CORNER)
            path.knots.push_back ({ normalize (node[1]), feather });
          path.knots.push_back ({ normalize (node[2]), feather });
        }
      std::size_t index = 0;
      for (int i = 0; i < curve.n; ++i)
        {
          if (curve.tag[i] == POTRACE_CORNER)
            ++index;
          else
            {
              path.knots[index ? index - 1 : path.knots.size () - 1].out
                  = normalize (curve.c[i][0]);
              path.knots[index].in = normalize (curve.c[i][1]);
            }
          ++index;
        }
      if (valid_shape (path))
        contours.push_back ({ std::move (path), p->sign == '-' });
    }
  return contours;
}

std::optional<stroke>
trace_path (const image_buffer &plane, const trace_grid &canvas,
            const stroke &path, double offset, bool smooth)
{
  auto curve = _trace (plane, smooth);
  if (curve.size () < 12)
    return {};
  const auto tolerance
      = smooth ? std::max (2 * canvas.scale, 3.) : .5 * canvas.scale;
  auto resized = fit_outline (
      std::move (curve), canvas.project (path), canvas.raster,
      std::copysign (std::max (.5, std::abs (offset * canvas.scale)), offset),
      tolerance);
  if (resized.knots.size () > 65536)
    return {};
  double feather = 0;
  for (const auto &k : path.knots)
    feather += k.radius;
  feather = std::max (.0005, feather / path.knots.size ());
  auto restore = [&] (mask_point p)
    {
      return canvas.normalized ({ double (p.x) * canvas.raster.width,
                                  double (p.y) * canvas.raster.height });
    };
  for (auto &k : resized.knots)
    {
      k.point = restore (k.point);
      k.in = restore (*k.in);
      k.out = restore (*k.out);
      k.radius = feather;
    }
  return resized;
}

std::optional<stroke>
resize_path (const stroke &path, pixel_rect bounds, double offset,
             path_quality quality, backend device, std::stop_token stop)
{
  if (!path.closed || path.knots.size () < 3 || !std::isfinite (offset)
      || quality.resolution < 1 || quality.resolution > 2048)
    throw std::invalid_argument ("invalid mask path resize");
  if (std::round (offset * 16) == 0)
    return path;
  const auto canvas = grid (path, bounds, offset, quality.resolution);
  auto plane
      = run_device (device, memory_budget (128 * 1024 * 1024), stop,
                    [&] (device_chain &chain)
                      { return offset_plane (chain, path, canvas, offset); })
            .pixels;
  check_canceled (stop);
  return trace_path (plane, canvas, path, offset, quality.smooth);
}
}
