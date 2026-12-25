/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/sensor.h"
#include "runtime/operation.h"
#include "runtime/point.h"

#include "dt_hl_primaries_cpu.h"
#include "dt_hl_rawprepare_float_cpu.h"
#include "dt_hl_rawprepare_u16_cpu.h"
#include "dt_hl_reorient_cpu.h"
#include "dt_hl_scharr_cpu.h"
#include "dt_hl_temperature_cpu.h"
#include "ops/demosaic/process.h"

#include <cmath>
#include <lcms2_plugin.h>
#include <stdexcept>

namespace dt
{
template <std::size_t N>
static cmsMAT3
_rows (const std::array<float, N> &columns)
{
  cmsMAT3 out;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      out.v[i].n[j] = columns[3 * j + i];
  return out;
}

static cmsMAT3
_product (const cmsMAT3 &a, const cmsMAT3 &b)
{
  cmsMAT3 result;
  _cmsMAT3per (&result, &a, &b);
  return result;
}

static cmsMAT3
_inverse (const cmsMAT3 &m)
{
  cmsMAT3 result;
  if (!_cmsMAT3inverse (&m, &result))
    throw std::invalid_argument ("singular color matrix");
  return result;
}

static cmsVEC3
_transform (const cmsMAT3 &m, const cmsVEC3 &v)
{
  cmsVEC3 result;
  _cmsMAT3eval (&result, &m, &v);
  return result;
}

static image_buffer
_convert (const image_buffer &rgb, const cmsMAT3 &m)
{
  auto output
      = image_buffer::allocate (rgb.bounds (), rgb.format (), rgb.grid ());
  if (dt_hl_primaries_cpu (rgb.raw (), m.v[0].n[0], m.v[1].n[0], m.v[2].n[0],
                           m.v[0].n[1], m.v[1].n[1], m.v[2].n[1], m.v[0].n[2],
                           m.v[1].n[2], m.v[2].n[2], output.raw ()))
    throw std::runtime_error ("sensor matrix transform failed");
  return output;
}

static camera_profile
_profile (const input_facts &facts)
{
  if (!facts.xyz_to_camera)
    throw std::invalid_argument ("missing camera matrix");
  cmsCIEXYZ white;
  if (facts.calibration_illuminant == 21)
    {
      constexpr cmsCIExyY d65{ .31271, .32902, 1. };
      cmsxyY2XYZ (&white, &d65);
    }
  else if (facts.calibration_illuminant == 23)
    white = *cmsD50_XYZ ();
  else
    throw std::invalid_argument ("unsupported camera reference illuminant");

  // normalize the DNG rows so an equal camera response maps to reference white
  // (common/colorspaces.c:2609-2626), then adapt the primaries to the ICC PCS
  const int colors = facts.fourth ? 4 : 3;
  std::array<cmsVEC3, 4> camera{};
  for (int i = 0; i < colors; ++i)
    {
      const auto *row = i < 3 ? facts.xyz_to_camera->data () + 3 * i
                              : facts.fourth->xyz.data ();
      const double response
          = row[0] * white.X + row[1] * white.Y + row[2] * white.Z;
      if (!(response > 0))
        throw std::invalid_argument ("invalid camera white response");
      for (int j = 0; j < 3; ++j)
        camera[i].n[j] = row[j] / response;
    }
  // four colors overdetermine XYZ. solve the normal equations as in
  // dt_colorspaces_pseudoinverse (common/colorspaces.c:2495-2530)
  cmsMAT3 system{ { camera[0], camera[1], camera[2] } };
  std::array<cmsVEC3, 4> sites{
    { { { 1, 0, 0 } }, { { 0, 1, 0 } }, { { 0, 0, 1 } } }
  };
  if (facts.fourth)
    {
      sites = camera;
      system = {};
      for (const auto &row : camera)
        for (int i = 0; i < 3; ++i)
          for (int j = 0; j < 3; ++j)
            system.v[i].n[j] += row.n[i] * row.n[j];
    }
  const auto inverse = _inverse (system);
  camera_profile result;
  if (const auto &n = facts.as_shot_neutral)
    result.as_shot_neutral = { (*n)[0], (*n)[1], (*n)[2],
                               facts.fourth ? facts.fourth->neutral : 0 };
  for (int i = 0; i < colors; ++i)
    {
      const auto column = _transform (inverse, sites[i]);
      const cmsCIEXYZ primary{ column.n[0], column.n[1], column.n[2] };
      cmsCIEXYZ adapted;
      if (!cmsAdaptToIlluminant (&adapted, &white, cmsD50_XYZ (), &primary))
        throw std::invalid_argument ("invalid camera primaries");
      result.to_xyz[3 * i] = adapted.X;
      result.to_xyz[3 * i + 1] = adapted.Y;
      result.to_xyz[3 * i + 2] = adapted.Z;
    }
  return result;
}

static sensor_columns
_to_working (const camera_profile &camera, const working_matrices &working)
{
  sensor_columns result;
  const auto from_xyz = _rows (working.from_xyz);
  for (int i = 0; i < 4; ++i)
    {
      const auto *xyz = camera.to_xyz.data () + 3 * i;
      const auto rgb = _transform (from_xyz, { { xyz[0], xyz[1], xyz[2] } });
      for (int j = 0; j < 3; ++j)
        result[3 * i + j] = rgb.n[j];
    }
  return result;
}

image_buffer
normalize_mosaic (const decoded_image &input)
{
  const auto &facts = input.facts;
  if (!facts.mosaic ())
    throw std::invalid_argument ("expected a sensor mosaic");
  const auto &b = facts.black;
  const float w = facts.white;
  // keep absolute coordinates for both black-level parity and every later CFA
  // lookup
  auto output = image_buffer::allocate (
      facts.active, { color_model::none, channel_role::sensor });
  const auto run = [&] (auto kernel, const auto &samples)
    {
      return kernel (samples.raw (), 0, 0, 0, 0, b[0], b[1], b[2], b[3],
                     w - b[0], w - b[1], w - b[2], w - b[3], output.raw ());
    };
  if (input.integer_mosaic () ? run (dt_hl_rawprepare_u16_cpu, input.raw ())
                              : run (dt_hl_rawprepare_float_cpu,
                                     std::get<image_buffer> (input.pixels)))
    throw std::runtime_error ("sensor normalization failed");
  return output;
}

image_buffer
apply_white_balance (const image_buffer &input, white_balance wb,
                     mosaic_pattern cfa)
{
  const bool rgb = input.format ().model == color_model::rgb;
  if (!rgb && input.format ().role != channel_role::sensor)
    throw std::invalid_argument ("white balance requires RGB or a mosaic");
  const auto &g = wb.gains;
  for (int c = 0; c < cfa.colors; ++c)
    if (!(g[c] > 0 && std::isfinite (g[c])))
      throw std::invalid_argument ("invalid white balance");
  auto output = image_buffer::allocate (input.bounds (), input.format (),
                                        input.grid ());
  const auto [a, b, c] = cfa.words;
  if (dt_hl_temperature_cpu (input.raw (), rgb ? 0 : cfa.filters, a, b, c,
                             g[0], g[1], g[2], rgb ? 1.f : g[3],
                             output.raw ()))
    throw std::runtime_error ("white balance failed");
  return output;
}

static prepared_mosaic
_mosaic (const prepared_stage &stage, const decoded_image &input,
         pixel_rect window, sensor_execution execution)
{
  auto patch = input;
  patch.facts.active = window;
  const mosaic_pattern cfa (input.facts);
  // sensor codes always enter the floating point stack as calibrated fractions
  auto mosaic = normalize_mosaic (patch);
  white_balance applied;
  for (std::size_t i = 0; i < stage.steps.size (); ++i)
    {
      const auto &step = stage.steps[i];
      const auto &op = stage.image->stack[step.index];
      if ((!step.produce.empty ()
           && !std::holds_alternative<demosaic> (op.params))
          || !step.measurements.empty () || op.coverage || op.opacity != 1
          || op.mode != DEVELOP_BLEND_NORMAL2)
        throw std::invalid_argument (
            "unsupported sensor side output or blend");
      if (std::holds_alternative<raw_prepare> (op.params))
        continue;
      if (const auto *local = std::get_if<operation_values> (&op.params))
        {
          const operation_context context{ *local,
                                           { tag<space::input> (
                                               input.facts.active) },
                                           stage.image->working,
                                           nullptr,
                                           nullptr,
                                           &input.facts };
          mosaic
              = run_operation (mosaic, context, execution.device,
                               memory_budget (execution.limit), execution.stop)
                    .pixels;
        }
      else if (const auto *wb = std::get_if<white_balance> (&op.params))
        {
          mosaic = apply_white_balance (mosaic, *wb, cfa);
          for (int c = 0; c < cfa.colors; ++c)
            applied.gains[c] *= wb->gains[c];
        }
      else if (const auto *d = std::get_if<demosaic> (&op.params))
        return { std::move (mosaic), applied, *d, i };
      else
        throw std::invalid_argument ("unsupported mosaic operation");
    }
  throw std::invalid_argument ("sensor stage ends before demosaic");
}

void
prepare_sensor (prepared_stage &stage, const decoded_image &input,
                const decode_admission &admit, const decode_admission &scratch,
                std::stop_token stop)
{
  const auto frame = input.facts.active;
  const auto count = std::size_t (frame.width) * frame.height;
  std::size_t extra = 0;
  bool global = false;
  for (const auto &step : stage.steps)
    {
      if (step.input.role != channel_role::sensor)
        break;
      const auto &params = stage.image->stack[step.index].params;
      if (auto *op = std::get_if<operation_values> (&params))
        {
          global = true;
          extra = std::max (
              extra,
              operation_scratch (*op, count, { tag<space::input> (frame) }));
        }
      if (auto *d = std::get_if<demosaic> (&params))
        global |= demosaic_support (*d, false).radius < 0;
    }
  if (!global)
    return;
  // only the calibrated sensor plane survives global analysis. RGB stages
  // can still process small windows with the resolved parameters
  if (admit)
    admit (count * sizeof (float));
  if (extra > SIZE_MAX - 2 * count * sizeof (float))
    throw std::bad_alloc ();
  if (scratch)
    scratch (extra + 2 * count * sizeof (float));
  check_canceled (stop);
  stage.sensor
      = _mosaic (stage, input, frame, { backend::cpu, SIZE_MAX, stop });
  resolve_sensor (*stage.sensor, input.facts, stop);
}

sensor_image
render_sensor (const prepared_stage &stage, const decoded_image &input,
               bool want_detail, std::optional<pixel_rect> window,
               sensor_execution execution)
{
  const auto kind = input.facts.kind ();
  if (input.source != stage.image->source || !input.facts.mosaic ()
      || stage.image->input != kind)
    throw std::invalid_argument ("sensor input does not match edit");
  // retain the sensor origin for black levels and CFA parity. the complete
  // orientation determines which raw sites back this output window.
  const auto &facts = input.facts;
  const grid_map full (facts.active, facts.exif_orientation);
  const auto output = window.value_or (full.bounds ());
  const auto area = full.required (output).value ();
  auto sensor
      = stage.sensor ? *stage.sensor : _mosaic (stage, input, area, execution);
  if (stage.sensor && area != facts.active)
    sensor.pixels = sensor.pixels.crop (area);
  const auto &step = stage.steps[sensor.step];
  // a monochrome sensor has no color calibration. its samples are neutral in
  // any working space, while four colors must leave the camera space at once.
  const bool combined
      = kind == input_kind::four_color || kind == input_kind::monochrome;
  const auto camera
      = kind == input_kind::monochrome ? camera_profile{} : _profile (facts);
  const auto columns
      = _to_working (camera, working_profile (stage.image->working));
  const auto result = run_device (
      execution.device, memory_budget (execution.limit), execution.stop,
      [&] (device_chain &chain)
        {
          return reconstruct (chain, sensor.pixels, facts, sensor.method,
                              sensor.balance, step.output,
                              combined ? columns : camera_rgb);
        });
  if (execution.stats)
    *execution.stats = result.stats;

  const grid_map map (area, facts.exif_orientation);
  auto oriented = image_buffer::allocate (output, step.output);
  if (dt_hl_reorient_cpu (result.pixels.raw (), map.transpose, map.x0, map.y0,
                          map.dx, map.dy, oriented.raw ()))
    throw std::runtime_error ("sensor orientation failed");

  std::optional<image_buffer> detail;
  if (want_detail)
    {
      // detail measures the camera signal before white balance
      // (develop/masks/detail.c:128). those gains no longer correspond to the
      // channels of combined sensor colors
      const auto g = combined ? white_balance{}.gains : sensor.balance.gains;
      detail = image_buffer::allocate (
          output, { color_model::none, channel_role::coverage });
      if (dt_hl_scharr_cpu (oriented.raw (), 1 / g[0], 1 / g[1], 1 / g[2],
                            detail->raw ()))
        throw std::runtime_error ("sensor detail extraction failed");
    }
  auto pixels
      = combined ? std::move (oriented) : _convert (oriented, _rows (columns));
  return { std::move (pixels), std::move (detail), camera, sensor.step + 1 };
}

std::array<float, 3>
camera_illuminant (const camera_profile &camera, white_balance effective)
{
  if (!camera.as_shot_neutral)
    throw std::invalid_argument ("missing as-shot neutral");
  const auto &neutral = *camera.as_shot_neutral;
  const auto &g = effective.gains;
  cmsVEC3 xyz{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 3; ++j)
      xyz.n[j] += camera.to_xyz[3 * i + j] * neutral[i] * g[i];
  if (!(xyz.n[1] > 0))
    throw std::invalid_argument ("invalid scene white");
  return { float (xyz.n[0] / xyz.n[1]), 1.f, float (xyz.n[2] / xyz.n[1]) };
}

image_buffer
apply_calibration (const image_buffer &input,
                   dt_colorspaces_color_profile_type_t working,
                   const calibration &params,
                   const std::optional<white_balance> &followed_balance,
                   const camera_profile &camera)
{
  if (input.format ().model != color_model::rgb)
    throw std::invalid_argument ("calibration requires RGB");
  const auto xyz = params.illuminant
                       ? *params.illuminant
                       : camera_illuminant (camera, followed_balance.value ());
  for (auto component : xyz)
    if (!(std::isfinite (component) && component > 0))
      throw std::invalid_argument ("invalid illuminant");

  // CAT16 at full adaptation (common/chromatic_adaptation.h:92,313-329).
  // fold into one linear operation, preserving negative and HDR working
  // samples
  constexpr cmsMAT3 cat{ { { { .401288, .650173, -.051461 } },
                           { { -.250268, 1.204414, .045854 } },
                           { { -.002079, .048952, .953127 } } } };
  const auto white
      = _transform (cat, { { cmsD50_XYZ ()->X, 1., cmsD50_XYZ ()->Z } });
  const auto origin
      = _transform (cat, { { xyz[0] / xyz[1], 1., xyz[2] / xyz[1] } });
  const auto &profile = working_profile (working);
  auto adapted = _product (cat, _rows (profile.to_xyz));
  for (int c = 0; c < 3; ++c)
    {
      if (!(origin.n[c] > 0))
        throw std::invalid_argument ("nonpositive cone response");
      for (double &value : adapted.v[c].n)
        value *= white.n[c] / origin.n[c];
    }
  return _convert (input, _product (_rows (profile.from_xyz),
                                    _product (_inverse (cat), adapted)));
}
}
