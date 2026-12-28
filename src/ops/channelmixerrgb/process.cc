/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/channelmixerrgb.h"
#include "ops/channelmixerrgb/prepare.h"
#include "runtime/camera.h"
#include "runtime/operation.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <tuple>

namespace dt::ops
{
namespace calibration
{
static float
_sum (const triple &v)
{
  return v[0] + v[1] + v[2];
}

static triple
_normalized (triple v, bool normalize)
{
  // a row that cancels has no neutral response to normalize
  const float sum = _sum (v);
  if (normalize && std::abs (sum) >= 0x1p-16f)
    for (auto &k : v)
      k /= sum;
  return v;
}

static triple
_centered (triple v, bool normalize, float sign)
{
  const float mean = normalize ? _sum (v) / 3 : 0;
  for (auto &k : v)
    k = sign * (k - mean);
  return v;
}

static cmsVEC3
_vector (const triple &v)
{
  return { { v[0], v[1], v[2] } };
}

transform
prepare (const channelmixerrgb_settings &p, const working_matrices &working)
{
  using enum calibration_space;
  constexpr cmsMAT3 identity{
    { { { 1, 0, 0 } }, { { 0, 1, 0 } }, { { 0, 0, 1 } } }
  };
  constexpr auto cones = std::bit_cast<cmsMAT3> (bradford_cones);
  transform t{};
  t.mix = { { _vector (_normalized (p.red, p.normalize_red)),
              _vector (_normalized (p.green, p.normalize_green)),
              _vector (_normalized (p.blue, p.normalize_blue)) } };
  switch (p.adaptation)
    {
    case rgb:
      t.from_xyz = matrix_of (working.from_xyz);
      t.to_xyz = matrix_of (working.to_xyz);
      t.white = { 1, 1, 1 };
      break;
    case xyz:
      t.from_xyz = t.to_xyz = identity;
      t.white = { .9642119944f, 1, .8251882845f };
      break;
    case cat16:
      t.from_xyz = std::bit_cast<cmsMAT3> (dt::cat16);
      t.to_xyz = inverse (t.from_xyz);
      t.white = { .994535f, 1.000997f, .833036f };
      break;
    case bradford:
    case nonlinear:
      t.from_xyz = cones;
      t.to_xyz = inverse (cones);
      t.white = { .996078f, 1.020646f, .818155f };
      break;
    }
  t.illuminant = t.white;
  if (adapts (p))
    {
      const auto [x, y] = light (p);
      const auto source
          = applied (t.from_xyz, { { x / y, 1, (1 - x - y) / y } });
      for (int i = 0; i < 3; ++i)
        t.illuminant[i] = source.n[i];
    }
  t.power = p.adaptation == nonlinear
                ? std::pow (.818155f / t.illuminant[2], .0834f)
                : 1;
  return t;
}
}

image_buffer
channelmixerrgb (device_chain &chain, const image_buffer &input,
                 const channelmixerrgb_settings &p,
                 const operation_context &context)
{
  using namespace calibration;
  const auto &profile = working_profile (context.working);
  const auto input_traits = context.frame.facts->traits ();
  const auto camera = input_traits.color_sensor ()
                              && input_traits.color == sensor_color::as_shot
                              && (context.reading
                                  || p.illuminant == scene_illuminant::as_shot)
                          ? camera_illuminant (context)
                          : std::nullopt;
  if (context.reading)
    context.reading->emplace (camera);
  auto to_pcs = matrix_of (profile.to_xyz);
  auto next = p;
  if (p.adaptation != calibration_space::rgb
      && (p.illuminant == scene_illuminant::as_shot
          || p.illuminant == scene_illuminant::custom))
    {
      // the sensor and v1 settings use D65, the mixer and ICC profile use D50
      const bool recorded = p.illuminant == scene_illuminant::as_shot;
      const auto xyz = recorded ? camera : light_of (p.x, p.y, 1. - p.x - p.y);
      next.illuminant = scene_illuminant::pipeline;
      if (xyz)
        {
          const cmsVEC3 white{ { d65_xyz[0], 1, d65_xyz[2] } };
          const auto from_pcs
              = adaptation (*cmsD50_XYZ (), { white.n[0], 1, white.n[2] });
          const auto adapted
              = product (adaptation (std::bit_cast<cmsMAT3> (cat16),
                                     _vector (*xyz), white),
                         from_pcs);
          const auto change = product (inverse (from_pcs), adapted);
          to_pcs = product (change, to_pcs);
        }
      constexpr channelmixerrgb_settings s{};
      if (p.gamut == 0 && !p.clip && p.red == s.red && p.green == s.green
          && p.blue == s.blue && p.saturation == triple{}
          && p.lightness == triple{} && p.gray == triple{})
        return xyz ? apply_matrix (chain, input,
                                   columns (product (
                                       matrix_of (profile.from_xyz), to_pcs)))
                   : input;
    }
  const auto t = prepare (next, profile);
  const bool nonlinear = p.adaptation == calibration_space::nonlinear;
  constexpr cmsMAT3 identity{
    { { { 1, 0, 0 } }, { { 0, 1, 0 } }, { { 0, 0, 1 } } }
  };
  const auto from_rgb = p.adaptation == calibration_space::rgb ? identity
                        : nonlinear ? to_pcs
                                    : product (t.from_xyz, to_pcs);
  auto sat = _centered (p.saturation, p.normalize_saturation, -1);
  if (!p.version)
    std::swap (sat[0], sat[2]);
  const auto brightness = _centered (p.lightness, p.normalize_lightness, 1);
  const auto gray = _normalized (p.gray, p.normalize_gray);
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  std::apply (
      [&] (auto... args)
        {
          chain.submit (kernels::channelmixerrgb, input, args..., t.power,
                        p.gamut == 0 ? 0.f : 1 / p.gamut,
                        int (p.adaptation == calibration_space::bradford),
                        int (nonlinear), p.version, int (p.clip),
                        int (p.gray != triple{}), output);
        },
      std::tuple_cat (columns (from_rgb), columns (product (t.to_xyz, t.mix)),
                      columns (t.from_xyz), columns (t.to_xyz),
                      profile.from_xyz, t.white, t.illuminant, sat, brightness,
                      gray));
  return output;
}
}
