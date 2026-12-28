/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "kernels/checker_patches.h"
#include "ops/channelmixerrgb/checker_data.h"
#include "runtime/camera.h"
#include "runtime/camera_profile.h"
#include "runtime/point.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::ops::calibration
{
const target &
chart (int index)
{
  static constexpr std::array targets{
    target{ 2.f / 3, .055f, 21, 18, classic },
    target{ 2.f / 3, .055f, 21, 18, passport },
    target{ 2.f / 3, .035f, 3, 0, spyder24 },
    target{ 2.f / 3, .035f, 27, 24, spyder48 },
    target{ 106.f / 150, .059f, 27, 24, photo }
  };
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

// exposure and black level are fitted in the original RGB primaries
static std::optional<cmsMAT3>
_input_matrix (const operation_context &context)
{
  const auto *facts = context.frame.facts;
  const auto working = matrix_of (working_profile (context.working).from_xyz);
  if (!facts)
    return working;
  const auto from_working = [&] (const auto &columns) -> std::optional<cmsMAT3>
    {
      const auto matrix = matrix_of (columns);
      cmsMAT3 reverse;
      if (!_cmsMAT3inverse (&matrix, &reverse))
        return {};
      return product (reverse, working);
    };
  if (context.camera)
    {
      const auto &colors = context.camera->colors;
      if (const auto *m = std::get_if<camera_profile::linear> (&colors))
        return from_working (*m);
      if (const auto *m = std::get_if<camera_profile::encoded> (&colors))
        return from_working (m->matrix);
      return {};
    }
  if (facts->raw ())
    {
      if (facts->fourth)
        return {};
      return from_working (camera_to_working (context));
    }
  const bool assigned = facts->assigned.type != DT_COLORSPACE_NONE;
  const auto type = assigned ? facts->assigned.type : facts->encoding;
  const auto &icc = assigned ? facts->assigned.icc : facts->embedded_profile;
  if (facts->samples != color_model::rgb)
    return {};
  if (icc)
    {
      if (const auto m = delivery_primaries ({ {}, icc, color_model::rgb }))
        return matrix_of (m->from_xyz);
      return {};
    }
  if (!assigned && facts->cicp == DT_COLORSPACE_XYZ)
    return matrix_of (cicp_xyz ().from_xyz);
  if (type == DT_COLORSPACE_NONE)
    return working;
  return from_working (input_to_working (type, context.working));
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
  result.input_from_xyz = _input_matrix (context);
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

// fit reference = (observed - black) / (white - black) in the input space
// so both endpoints can be taken back through a preceding exposure
static std::optional<checker_levels>
_levels (const cmsMAT3 &input, std::span<const cmsVEC3> observed,
         std::span<const cmsVEC3> reference, double white_scale)
{
  double x_mean = 0, y_mean = 0, variance = 0, covariance = 0;
  int n = 0;
  for (size_t k = 0; k < observed.size (); ++k)
    {
      const auto x = applied (input, observed[k]);
      const auto y = applied (input, reference[k]);
      for (int j = 0; j < 3; ++j)
        {
          const double dx = x.n[j] - x_mean;
          x_mean += dx / ++n;
          y_mean += (y.n[j] - y_mean) / n;
          variance += dx * (x.n[j] - x_mean);
          covariance += dx * (y.n[j] - y_mean);
        }
    }
  if (!(variance > 0 && covariance > 0))
    return {};
  const double range = variance / covariance;
  const double black = x_mean - y_mean * range;
  return checker_levels{ black / white_scale, (black + range) / white_scale };
}

std::expected<exposure_settings, normalization_error>
checker_result::exposure (const edit &image, instance_id id,
                          exposure_facts facts) const
{
  std::optional<exposure_settings> prior;
  for (const auto &item : image.stack)
    {
      if (item.id == id)
        break;
      if (!item.enabled || !item.params.is<exposure_settings> ())
        continue;
      const auto settings = item.params.as<exposure_settings> ();
      if (prior || settings.deflicker
          || (item.blend_enabled && item.has_blend ()))
        return std::unexpected (normalization_error::upstream);
      prior = settings;
    }
  if (!levels)
    return std::unexpected (normalization_error::fit);
  auto [black, white] = *levels;
  auto next
      = prior.value_or (exposure_settings{ .compensate_highlights = false });
  if (prior)
    {
      const auto transform = resolve_exposure (next, facts);
      black = black / transform.scale + transform.black;
      white = white / transform.scale + transform.black;
    }
  const auto bias = exposure_compensation (next, facts);
  if (next.gain_after_black)
    white = black + (white - black) * std::exp2 (bias);
  if (!(white > 0))
    return std::unexpected (normalization_error::fit);
  next.ev = -std::log2 (white) - (next.gain_after_black ? 0 : bias);
  next.black = black;
  if (!valid_operation (next))
    return std::unexpected (normalization_error::fit);
  return next;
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
  double white_scale = 1;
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
          const auto scale = _cmsVEC3length (&reference.back ()) / norm;
          if (k == size_t (target.white))
            white_scale = scale;
          for (auto &v : sample.n)
            v *= scale;
        }
    }
  checker_result result{};
  if (reading.input_from_xyz)
    result.levels
        = _levels (*reading.input_from_xyz, observed, reference, white_scale);
  const auto measure = [&] (checker_error &summary, size_t k)
    {
      const auto e = _error (target.patches[k].reference, observed[k]);
      summary.mean += e / observed.size ();
      summary.maximum = std::max (summary.maximum, e);
      return e;
    };
  if (!request.validate)
    {
      auto next = p;
      const auto white
          = match_light (prepare (p, working), observed[target.gray],
                         reference[target.gray], false);
      next.illuminant = scene_illuminant::manual;
      next.x = white.x;
      next.y = white.y;
      if (const auto t = correlated_temperature (white).temperature)
        next.temperature = t;
      next.checker_box = request.corners;
      const auto t = prepare (next, working);
      // three weighted least-squares fits share the same normal matrix
      cmsMAT3 a{}, b{};
      for (size_t k = 0; k < observed.size (); ++k)
        {
          auto &sample = observed[k];
          measure (result.input, k);
          sample = balanced (t, sample, false);
          const auto &ref = target.patches[k].reference;
          const auto w
              = _weight (request.strategy, ref, measure (result.balanced, k));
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
    result.errors.push_back (measure (result.output, k));
  return result;
}
}
