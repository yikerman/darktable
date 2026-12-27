/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/camera_profile.h"
#include "codecs/dng_profile.h"
#include "codecs/input.h"
#include "core/contract.hpp"
#include "kernels/dng_look.h"
#include "kernels/hdr_to_hdr.h"
#include "kernels/lab_to_rgb.h"
#include "kernels/sdr_to_rgb.h"
#include "kernels/table_input.h"
#include "kernels/table_output.h"
#include "runtime/camera.h"
#include "runtime/matrix.h"
#include "runtime/point.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace dt
{
namespace
{
constexpr auto cat = std::bit_cast<cmsMAT3> (cat16);
constexpr cmsVEC3 d65{ { d65_xyz[0], d65_xyz[1], d65_xyz[2] } };

cmsMAT3
_rows (std::span<const float> m)
{
  cmsMAT3 result;
  for (int i = 0; i < 9; ++i)
    result.v[i / 3].n[i % 3] = m[i];
  return result;
}

cmsMAT3
_scaled (const cmsMAT3 &m, double k)
{
  return product (diagonal ({ { k, k, k } }), m);
}

cmsMAT3
_from_pcs ()
{
  return adaptation (*cmsD50_XYZ (), { d65.n[0], d65.n[1], d65.n[2] });
}

struct chromaticity
{
  double x, y;

  double
  temperature () const
  {
    return dng_temperature (x, y);
  }

  cmsVEC3
  xyz () const
  {
    return { { x / y, 1, (1 - x - y) / y } };
  }
};

// the values that a profile has for a light of this temperature: between the
// two nearest of its own, linear in the inverse temperature, and those of the
// last one beyond. empty if no light has any
std::vector<float>
_blend (const dng_profile &profile, double temperature, const auto &values)
{
  const dng_profile::light *low = nullptr, *high = nullptr;
  for (const auto &light : profile.lights)
    {
      if (values (light).empty ())
        continue;
      const auto t = light.temperature;
      if (t <= temperature && (!low || t > low->temperature))
        low = &light;
      if (t >= temperature && (!high || t < high->temperature))
        high = &light;
    }
  if (!low && !high)
    return {};
  if (!low)
    low = high;
  if (!high)
    high = low;
  const std::span<const float> a = values (*low), b = values (*high);
  std::vector<float> result (a.begin (), a.end ());
  if (low->temperature == high->temperature)
    return result;
  const double weight = (1 / temperature - 1 / high->temperature)
                        / (1 / low->temperature - 1 / high->temperature);
  for (std::size_t i = 0; i < result.size (); ++i)
    result[i] = float (weight * a[i] + (1 - weight) * b[i]);
  return result;
}

// how a camera sees with a DNG profile, see DNG 1.7.1, chapter 6
struct dng_colors
{
  const dng_profile &profile;
  const dng_camera &camera;

  // the deviation of this camera from its model
  cmsMAT3
  individual (double temperature) const
  {
    static constexpr std::array<float, 9> same{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    const auto own = _blend (
        profile, temperature,
        [&] (const dng_profile::light &light) -> std::span<const float>
          {
            const auto &m = camera.calibration[light.index];
            return m && camera.signature == profile.signature ? *m : same;
          });
    const auto &g = camera.balance;
    return product (diagonal ({ { g[0], g[1], g[2] } }), _rows (own));
  }

  cmsMAT3
  from_xyz (double temperature) const
  {
    return product (
        individual (temperature),
        _rows (_blend (profile, temperature,
                       [] (const dng_profile::light &light)
                         { return std::span<const float> (light.color); })));
  }

  // the light that gives this neutral. the matrix depends on it in turn
  std::optional<chromaticity>
  light_of (const cmsVEC3 &neutral) const
  {
    chromaticity light{ .3457, .3585 };
    for (int i = 0; i < 30; ++i)
      {
        const auto xyz
            = applied (inverse (from_xyz (light.temperature ())), neutral);
        const auto sum = xyz.n[0] + xyz.n[1] + xyz.n[2];
        const chromaticity next{ xyz.n[0] / sum, xyz.n[1] / sum };
        if (!usable_light (next.x, next.y))
          return {};
        const auto change
            = std::abs (next.x - light.x) + std::abs (next.y - light.y);
        light = next;
        if (change < 1e-7)
          break;
      }
    return light;
  }

  // from the camera to XYZ D50, with the neutral as white
  cmsMAT3
  to_pcs (double temperature, const cmsVEC3 &neutral,
          const cmsVEC3 &white) const
  {
    const auto forward
        = _blend (profile, temperature,
                  [] (const dng_profile::light &light)
                    {
                      return light.forward
                                 ? std::span<const float> (*light.forward)
                                 : std::span<const float> ();
                    });
    if (forward.empty ())
      return product (
          adaptation ({ white.n[0], white.n[1], white.n[2] }, *cmsD50_XYZ ()),
          inverse (from_xyz (temperature)));
    const auto model = inverse (individual (temperature));
    const auto balanced = applied (model, neutral);
    return product (
        _rows (forward),
        product (diagonal ({ { 1 / balanced.n[0], 1 / balanced.n[1],
                               1 / balanced.n[2] } }),
                 model));
  }
};

// of a profile that has something to do with this camera, so that no light
// becomes too bright for a float
std::array<float, 9>
_columns (const cmsMAT3 &m)
{
  const auto result = columns (m);
  if (!std::ranges::all_of (result,
                            [] (float v) { return std::abs (v) < 1e6f; }))
    throw std::invalid_argument ("the profile is for another camera");
  return result;
}

decltype (camera_profile::look::map)
_table (const dng_profile &profile, const std::vector<float> &values)
{
  auto table = std::make_shared<Halide::Runtime::Buffer<float>> (
      3, profile.saturations, profile.hues, profile.values);
  std::ranges::copy (values, table->data ());
  table->set_host_dirty ();
  return table;
}

void
_bind_dng (camera_profile &result, const dng_profile &profile,
           const input_facts &facts, const cmsMAT3 &from_pcs,
           const cmsMAT3 &unbalanced)
{
  const dng_camera standard_camera;
  const dng_colors colors{ profile, facts.dng ? *facts.dng : standard_camera };
  constexpr chromaticity standard{ DT_D65_X, DT_D65_Y };
  std::optional<chromaticity> recorded;
  cmsVEC3 neutral;
  if (const auto &xy = colors.camera.white_xy;
      xy && usable_light ((*xy)[0], (*xy)[1]))
    {
      recorded = { (*xy)[0], (*xy)[1] };
      neutral = applied (colors.from_xyz (recorded->temperature ()),
                         recorded->xyz ());
    }
  else if (const auto &n = facts.as_shot_neutral)
    {
      neutral = { { (*n)[0], (*n)[1], (*n)[2] } };
      recorded = colors.light_of (neutral);
    }
  else
    neutral = applied (colors.from_xyz (standard.temperature ()), d65);
  const auto light = recorded.value_or (standard);
  if (recorded)
    {
      const auto xyz = light.xyz ();
      result.illuminant = light_of (xyz.n[0], xyz.n[1], xyz.n[2]);
    }
  const auto &n = neutral.n;
  if (!(n[0] > 0 && n[1] > 0 && n[2] > 0))
    throw std::invalid_argument ("the profile is for another camera");

  // the profile shows the scene as if its light was D50. put the light back,
  // because adapting it is up to channelmixerrgb. both use the same cones, so
  // that together they give what the profile says
  const auto temperature = light.temperature ();
  auto to_pcs = colors.to_pcs (temperature, neutral, light.xyz ());
  to_pcs = _scaled (to_pcs, n[1] / applied (to_pcs, neutral).n[1]);
  to_pcs = product (to_pcs, unbalanced);
  const auto pcs_to_d65 = _from_pcs ();
  const auto lit = product (
      from_pcs,
      product (inverse (pcs_to_d65),
               product (adaptation (cat, d65, light.xyz ()), pcs_to_d65)));

  const auto map
      = _blend (profile, temperature, [] (const dng_profile::light &l)
                  { return std::span<const float> (l.map); });
  if (map.empty ())
    {
      result.colors = _columns (product (lit, to_pcs));
      return;
    }
  // the value one is white where the first color of the sensor clips
  const double level = std::max ({ n[0], n[1], n[2] }) / n[1];
  const auto &prophoto = working_profile (DT_COLORSPACE_PROPHOTO_RGB);
  result.colors = camera_profile::look{
    _columns (
        _scaled (product (matrix_of (prophoto.from_xyz), to_pcs), level)),
    _columns (_scaled (product (lit, matrix_of (prophoto.to_xyz)), 1 / level)),
    _table (profile, map), profile.encoded, profile.hdr && profile.values > 1
  };
}

// one color of the balanced sensor
std::array<float, 4>
_convert (const camera_profile::tables &transform, std::array<float, 4> rgb)
{
  const auto bright = std::max ({ 1.f, rgb[0], rgb[1], rgb[2] });
  for (auto &v : rgb)
    v /= bright;
  std::array<float, 4> result{};
  cmsDoTransform (transform.get (), rgb.data (), result.data (), 1);
  for (auto &v : result)
    v *= bright;
  return result;
}
}

camera_profile::camera_profile (const input_facts &facts,
                                const input_color &chosen,
                                const std::map<asset_id, pinned_asset> &assets,
                                dt_colorspaces_color_profile_type_t working,
                                const sensor_levels &gains)
{
  const auto from_pcs = matrix_of (working_profile (working).from_xyz);
  const auto unbalanced
      = diagonal ({ { 1. / gains[0], 1. / gains[1], 1. / gains[2] } });
  if (chosen.profile == DT_COLORSPACE_DNG_LOOK)
    {
      _bind_dng (*this, present (present (facts.dng.get ()).profile), facts,
                 from_pcs, unbalanced);
      return;
    }
  const auto *file = chosen.icc ? &assets.at (*chosen.icc) : nullptr;
  if (file && is_dcp (file->bytes ()))
    {
      _bind_dng (*this, read_dcp (file->bytes ()), facts, from_pcs,
                 unbalanced);
      return;
    }

  std::optional<linear> to_xyz;
  if (file)
    to_xyz = linear_primaries (*file);
  else if (chosen.profile == DT_COLORSPACE_STANDARD_MATRIX)
    {
      const auto &matrix
          = facts.dng ? facts.dng->standard : facts.xyz_to_camera;
      std::ranges::copy_n (camera_to_pcs (present (matrix)).begin (), 9,
                           to_xyz.emplace ().begin ());
    }
  else if (builtin_input (chosen.profile))
    {
      const auto matrix = input_to_working (chosen.profile, working);
      if (linear_input (chosen.profile))
        colors = matrix;
      else
        colors = encoded{ chosen.profile, matrix };
    }
  else
    to_xyz = facts.matrices.at (chosen.profile);
  if (to_xyz)
    colors = columns (product (from_pcs, matrix_of (*to_xyz)));
  else if (file)
    colors = rgb_transform (*file, linear_icc (working));

  if (const auto &n = facts.as_shot_neutral)
    {
      const std::array<float, 4> seen{ (*n)[0] * gains[0], (*n)[1] * gains[1],
                                       (*n)[2] * gains[2], 0 };
      cmsVEC3 rgb{ { seen[0], seen[1], seen[2] } };
      if (const auto *transform = std::get_if<tables> (&colors))
        {
          const auto out = _convert (*transform, seen);
          rgb = { { out[0], out[1], out[2] } };
        }
      else if (const auto *matrix = std::get_if<linear> (&colors))
        rgb = applied (matrix_of (*matrix), rgb);
      else
        {
          auto sample = image_buffer::allocate (
              { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
          std::ranges::copy (seen, &sample (0, 0));
          const auto out
              = on_host ([&] (device_chain &chain)
                           { return apply_profile (chain, sample, *this); });
          rgb = { { out (0, 0), out (0, 0, 1), out (0, 0, 2) } };
        }
      const auto xyz = applied (
          product (_from_pcs (), matrix_of (working_profile (working).to_xyz)),
          rgb);
      illuminant = light_of (xyz.n[0], xyz.n[1], xyz.n[2]);
    }
}

image_buffer
apply_profile (device_chain &chain, const image_buffer &sensor,
               const camera_profile &profile)
{
  const auto *transform
      = std::get_if<camera_profile::tables> (&profile.colors);
  if (!transform)
    {
      if (const auto *matrix
          = std::get_if<camera_profile::linear> (&profile.colors))
        return apply_matrix (chain, sensor, *matrix);
      if (const auto *source
          = std::get_if<camera_profile::encoded> (&profile.colors))
        {
          const auto &m = source->matrix;
          const auto convert = [&] (const auto &kernel, auto... args)
            {
              return invoke_image (chain, sensor.bounds (), sensor.format (),
                                   sensor.grid (), kernel, sensor, m[0], m[1],
                                   m[2], m[3], m[4], m[5], m[6], m[7], m[8],
                                   args...);
            };
          if (source->type == DT_COLORSPACE_LAB)
            return convert (kernels::lab_to_rgb);
          if (const auto transfer = dt_colorspaces_hdr_transfer (source->type))
            return convert (kernels::hdr_to_hdr, transfer, DT_HDR_NONE);
          return convert (kernels::sdr_to_rgb, source->type);
        }
      const auto &look = std::get<camera_profile::look> (profile.colors);
      const auto &a = look.to_prophoto, &b = look.to_working;
      return invoke_image (chain, sensor.bounds (), sensor.format (),
                           sensor.grid (), kernels::dng_look, sensor, look.map,
                           int (look.encoded), int (look.hdr), a[0], a[1],
                           a[2], a[3], a[4], a[5], a[6], a[7], a[8], b[0],
                           b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8]);
    }

  const auto inside
      = invoke_image (chain, sensor.bounds (), sensor.format (),
                      sensor.grid (), kernels::table_input, sensor);
  chain.read_host (inside);
  return invoke_image (chain, sensor.bounds (), sensor.format (),
                       sensor.grid (), kernels::table_output,
                       transformed (*transform, inside), sensor);
}
}
