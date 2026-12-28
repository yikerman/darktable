/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/checker_patches.h"
#include "ops/channelmixerrgb/checker_data.h"
#include "runtime/camera.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::ops::calibration
{
const target &
chart (int index)
{
  static constexpr std::array targets{ target{ 2.f / 3, .055f, 21, classic },
                                       target{ 2.f / 3, .055f, 21, passport },
                                       target{ 2.f / 3, .035f, 3, spyder24 },
                                       target{ 2.f / 3, .035f, 27, spyder48 },
                                       target{ 106.f / 150, .059f, 27,
                                               photo } };
  return targets.at (index);
}

bool
convex (const std::array<float, 8> &q)
{
  // a reflected downstream frame reverses all four turns
  bool clockwise = false;
  for (int i = 0; i < 8; i += 2)
    {
      const auto j = (i + 2) % 8, k = (i + 4) % 8;
      const auto turn = (q[j] - q[i]) * (q[k + 1] - q[i + 1])
                        - (q[j + 1] - q[i + 1]) * (q[k] - q[i]);
      if (!(std::abs (turn) > 1e-7f) || (i && clockwise != (turn > 0)))
        return false;
      clockwise = turn > 0;
    }
  return true;
}

cmsMAT3
projection (const std::array<float, 8> &q)
{
  if (!convex (q))
    throw std::invalid_argument ("invalid checker corners");
  // homogeneous columns are the first, second and fourth corners scaled
  // so their combination at (1,1) maps to the third
  const cmsMAT3 basis{
    { { { q[0], q[2], q[6] } }, { { q[1], q[3], q[7] } }, { { 1, 1, 1 } } }
  };
  const auto k = applied (inverse (basis), { { q[4], q[5], 1 } });
  const auto b = -k.n[1] / k.n[0], d = -k.n[2] / k.n[0];
  return product (basis,
                  { { { { -1, -1, 1 } }, { { b, 0, 0 } }, { { 0, d, 0 } } } });
}

xy
project (const cmsMAT3 &model, xy point)
{
  const auto v = applied (model, { { point.x, point.y, 1 } });
  return { float (v.n[0] / v.n[2]), float (v.n[1] / v.n[2]) };
}

checker_reading
read_checker (device_chain &chain, const image_buffer &pixels,
              const channelmixerrgb_settings &,
              const operation_context &context, const checker_request &request)
{
  const auto &target = chart (request.chart);
  const auto frame = context.frame.bounds;
  const auto tile = pixels.bounds ();
  // match edit_projection at fractional grids. the rounded extent can
  // include an extra output sample at each edge
  const auto native = context.frame.native;
  const auto grid = pixels.grid ();
  const bool scaled = native && grid != sample_grid{};
  const auto w = scaled ? native->width * grid.scale : frame.width;
  const auto h = scaled ? native->height * grid.scale : frame.height;
  const auto x0 = scaled ? -grid.offset_x * grid.scale : frame.x;
  const auto y0 = scaled ? -grid.offset_y * grid.scale : frame.y;
  const auto model = product (cmsMAT3{ { { { w, 0, x0 - tile.x } },
                                         { { 0, h, y0 - tile.y } },
                                         { { 0, 0, 1 } } } },
                              projection (request.corners));
  const auto inv = inverse (model);
  std::array<float, 9> rows{};
  for (int i = 0; i < 9; ++i)
    rows[i] = inv.v[i / 3].n[i % 3];
  const float rx
      = target.radius * std::hypot (1.f, target.aspect) * request.scale,
      ry = rx / target.aspect;
  const int n = int (target.patches.size ());
  auto boxes = std::make_shared<Halide::Runtime::Buffer<float>> (6 * n);
  for (int i = 0; i < n; ++i)
    {
      const auto [u, v] = target.patches[i].center;
      float left = tile.width, top = tile.height, right = 0, bottom = 0;
      for (auto x : { u - rx, u + rx })
        for (auto y : { v - ry, v + ry })
          {
            const auto point = project (model, { x, y });
            left = std::min (left, point.x);
            top = std::min (top, point.y);
            right = std::max (right, point.x);
            bottom = std::max (bottom, point.y);
          }
      auto *box = boxes->data () + 6 * i;
      box[0] = std::max (0.f, std::floor (left));
      box[1] = std::min (float (tile.width), std::ceil (right));
      box[2] = std::max (0.f, std::floor (top));
      box[3] = std::min (float (tile.height), std::ceil (bottom));
      box[4] = u;
      box[5] = v;
    }
  auto sums = chain.array<float> ({ 4, n });
  std::apply (
      [&] (auto... matrix)
        {
          chain.submit (kernels::checker_patches, pixels, boxes, matrix..., rx,
                        ry, sums);
        },
      rows);
  chain.read_host (sums);
  checker_reading result{ request, {}, context.working };
  result.sums.reserve (n);
  for (int i = 0; i < n; ++i)
    std::copy_n (sums->data () + 4 * i, 4,
                 result.sums.emplace_back ().begin ());
  return result;
}

input_analysis
checker_analysis (checker_request request)
{
  return
      [request] (device_chain &chain, const image_buffer &input,
                 const bound_operation &op, const operation_context &context,
                 const memory_budget &budget, std::stop_token stop)
    {
      const auto n = chart (request.chart).patches.size ();
      auto keep = budget.reserve (n * 4 * sizeof (float), stop);
      const auto scratch = budget.reserve (
          n * sizeof (float) * (6 + 4ull * input.bounds ().height), stop);
      // validation reads the candidate before blending or masking
      const auto pixels = request.validate
                              ? apply_operation (chain, input, op, context)
                              : input;
      auto result = read_checker (chain, pixels,
                                  op.settings.as<channelmixerrgb_settings> (),
                                  context, request);
      result.held = std::move (keep);
      return typed_settings (std::move (result));
    };
}

xy
match_light (const transform &t, cmsVEC3 input, cmsVEC3 goal, bool mix)
{
  const auto sample = applied (t.from_xyz, input);
  auto target = applied (t.from_xyz, goal);
  if (mix)
    target = applied (inverse (t.mix), target);
  cmsVEC3 required{};
  for (int i = 0; i < 3; ++i)
    required.n[i] = t.white[i] * sample.n[i] / target.n[i];
  const auto xyz = applied (t.to_xyz, required);
  const double sum = xyz.n[0] + xyz.n[1] + xyz.n[2];
  xy result{ float (xyz.n[0] / sum), float (xyz.n[1] / sum) };
  if (!(xyz.n[1] > 0 && usable_light (result.x, result.y)))
    throw std::invalid_argument ("unusable illuminant");
  return result;
}

cmsVEC3
balanced (const transform &t, cmsVEC3 xyz, bool mix)
{
  auto cone = applied (t.from_xyz, xyz);
  for (int i = 0; i < 3; ++i)
    {
      const double base = cone.n[i] / t.illuminant[i];
      cone.n[i] = t.white[i]
                  * (i == 2 && base > 0 && xyz.n[1] > 0
                         ? xyz.n[1] * std::pow (base / xyz.n[1], t.power)
                         : base);
    }
  return applied (t.to_xyz, mix ? applied (t.mix, cone) : cone);
}

static double
_error (const cmsCIELab &ref, const cmsVEC3 &xyz)
{
  cmsCIELab actual;
  const cmsCIEXYZ value{ xyz.n[0], xyz.n[1], xyz.n[2] };
  cmsXYZ2Lab (nullptr, &actual, &value);
  return cmsCIE2000DeltaE (&ref, &actual, 1, 1, 1);
}

static double
_weight (int strategy, const cmsCIELab &ref, double error)
{
  const double c = std::hypot (ref.a, ref.b);
  switch (strategy)
    {
    case 1:
      return 1 - c / 128;
    case 2:
      return c / 128;
    case 3:
    case 4:
    case 5:
      {
        const double hue = strategy == 3 ? 1 : strategy == 4 ? 2.23 : -1.93;
        const double d = c ? std::remainder (std::atan2 (ref.b, ref.a) - hue,
                                             2 * std::numbers::pi)
                           : 0;
        return std::exp (-d * d / 2);
      }
    case 6:
      return 1 / std::sqrt (std::max (1e-7, error));
    case 7:
      return std::sqrt (std::max (1e-7, error));
    default:
      return 1;
    }
}

checker_result
solve_checker (const checker_reading &reading,
               const channelmixerrgb_settings &p)
{
  const auto &request = reading.request;
  const auto &target = chart (request.chart);
  const auto &working = working_profile (reading.working);
  const auto to_xyz = matrix_of (working.to_xyz);
  std::vector<cmsVEC3> reference, observed;
  for (size_t k = 0; k < target.patches.size (); ++k)
    {
      const auto &[r, g, b, n] = reading.sums.at (k);
      if (!(n > 0))
        throw std::invalid_argument ("missing chart patch");
      auto &sample = observed.emplace_back (
          applied (to_xyz, { { r / n, g / n, b / n } }));
      cmsCIEXYZ xyz;
      cmsLab2XYZ (nullptr, &xyz, &target.patches[k].reference);
      reference.push_back ({ { xyz.X, xyz.Y, xyz.Z } });
      if (!request.validate)
        {
          const double norm = _cmsVEC3length (&sample);
          if (!(norm > 0))
            throw std::invalid_argument ("empty chart patch");
          for (auto &v : sample.n)
            v *= _cmsVEC3length (&reference.back ()) / norm;
        }
    }
  checker_result result{};
  if (!request.validate)
    {
      auto next = p;
      const auto white
          = match_light (prepare (p, working), observed[target.gray],
                         reference[target.gray], false);
      next.illuminant = scene_illuminant::manual;
      next.x = white.x;
      next.y = white.y;
      next.checker_box = request.corners;
      const auto t = prepare (next, working);
      // three weighted least-squares fits share the same normal matrix
      cmsMAT3 a{}, b{};
      for (size_t k = 0; k < observed.size (); ++k)
        {
          auto &sample = observed[k];
          sample = balanced (t, sample, false);
          const auto &ref = target.patches[k].reference;
          const auto w = _weight (request.strategy, ref, _error (ref, sample));
          const auto source = applied (t.from_xyz, sample),
                     dest = applied (t.from_xyz, reference[k]);
          for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
              {
                a.v[i].n[j] += w * source.n[i] * source.n[j];
                b.v[i].n[j] += w * dest.n[i] * source.n[j];
              }
        }
      // rescale both sides equally before the absolute determinant test in
      // LittleCMS
      const double scale
          = std::max ({ a.v[0].n[0], a.v[1].n[1], a.v[2].n[2] });
      if (!(scale > 0))
        throw std::invalid_argument ("empty profile");
      for (auto *matrix : { &a, &b })
        for (auto &row : matrix->v)
          for (auto &v : row.n)
            v /= scale;
      const auto mix = product (b, inverse (a));
      for (int j = 0; j < 3; ++j)
        {
          next.red[j] = mix.v[0].n[j];
          next.green[j] = mix.v[1].n[j];
          next.blue[j] = mix.v[2].n[j];
        }
      if (!valid_operation (next))
        throw std::invalid_argument ("profile exceeds mixer limits");
      result.profile = next;
      for (auto &sample : observed)
        sample
            = applied (t.to_xyz, applied (mix, applied (t.from_xyz, sample)));
    }
  for (size_t k = 0; k < observed.size (); ++k)
    {
      const auto e = float (_error (target.patches[k].reference, observed[k]));
      result.errors.push_back (e);
      result.mean += e / observed.size ();
      result.maximum = std::max (result.maximum, e);
    }
  return result;
}
}
