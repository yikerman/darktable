/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/sensor.h"
#include "develop/render/point.h"
#include "develop/render/operation.h"

#include "dt_hl_demosaic_ppg_cpu.h"
#include "dt_hl_primaries_cpu.h"
#include "dt_hl_rawprepare_u16_cpu.h"
#include "dt_hl_reorient_cpu.h"
#include "dt_hl_scharr_cpu.h"
#include "dt_hl_temperature_cpu.h"

#include <lcms2_plugin.h>
#include <cmath>
#include <stdexcept>

namespace dt
{
using matrix = std::array<float, 9>;

static cmsMAT3 _rows(const matrix &columns)
{
  cmsMAT3 out;
  for(int i = 0; i < 3; ++i)
    for(int j = 0; j < 3; ++j) out.v[i].n[j] = columns[3*j+i];
  return out;
}

static cmsMAT3 _product(const cmsMAT3 &a, const cmsMAT3 &b)
{
  cmsMAT3 result;
  _cmsMAT3per(&result, &a, &b);
  return result;
}

static cmsMAT3 _inverse(const cmsMAT3 &m)
{
  cmsMAT3 result;
  if(!_cmsMAT3inverse(&m, &result)) throw std::invalid_argument("singular color matrix");
  return result;
}

static cmsVEC3 _transform(const cmsMAT3 &m, const cmsVEC3 &v)
{
  cmsVEC3 result;
  _cmsMAT3eval(&result, &m, &v);
  return result;
}

static image_buffer _convert(const image_buffer &rgb, const cmsMAT3 &m)
{
  auto output = image_buffer::allocate(rgb.bounds(), rgb.format(), rgb.grid());
  if(dt_hl_primaries_cpu(rgb.raw(), m.v[0].n[0], m.v[1].n[0], m.v[2].n[0],
                          m.v[0].n[1], m.v[1].n[1], m.v[2].n[1],
                          m.v[0].n[2], m.v[1].n[2], m.v[2].n[2], output.raw()))
    throw std::runtime_error("sensor matrix transform failed");
  return output;
}

static camera_profile _profile(const input_facts &facts)
{
  if(!facts.xyz_to_camera) throw std::invalid_argument("missing camera matrix");
  cmsCIEXYZ white;
  if(facts.calibration_illuminant == 21)
  {
    constexpr cmsCIExyY d65{.31271, .32902, 1.};
    cmsxyY2XYZ(&white, &d65);
  }
  else if(facts.calibration_illuminant == 23) white = *cmsD50_XYZ();
  else throw std::invalid_argument("unsupported camera reference illuminant");

  // normalize the DNG rows so an equal camera triple maps to reference white
  // (common/colorspaces.c:2609-2626), then adapt the primaries to the ICC PCS
  cmsMAT3 to_camera;
  for(int i = 0; i < 3; ++i)
  {
    const auto *row = facts.xyz_to_camera->data() + 3*i;
    const double response = row[0]*white.X + row[1]*white.Y + row[2]*white.Z;
    if(!(response > 0)) throw std::invalid_argument("invalid camera white response");
    for(int j = 0; j < 3; ++j) to_camera.v[i].n[j] = row[j] / response;
  }
  const auto inverse = _inverse(to_camera);
  camera_profile result{{}, facts.as_shot_neutral};
  for(int i = 0; i < 3; ++i)
  {
    const cmsCIEXYZ primary{inverse.v[0].n[i], inverse.v[1].n[i], inverse.v[2].n[i]};
    cmsCIEXYZ adapted;
    if(!cmsAdaptToIlluminant(&adapted, &white, cmsD50_XYZ(), &primary))
      throw std::invalid_argument("invalid camera primaries");
    result.to_xyz[3*i] = adapted.X;
    result.to_xyz[3*i+1] = adapted.Y;
    result.to_xyz[3*i+2] = adapted.Z;
  }
  return result;
}

image_buffer normalize_bayer(const decoded_image &input)
{
  const auto &facts = input.facts;
  if(facts.decoder != image_decoder::bayer) throw std::invalid_argument("expected a Bayer original");
  const auto &b = facts.black;
  const float w = facts.white;
  // keep absolute coordinates for both black-level parity and every later CFA lookup
  auto output = image_buffer::allocate(facts.active, {color_model::none, channel_role::sensor});
  if(dt_hl_rawprepare_u16_cpu(input.raw().raw(), 0, 0, 0, 0, b[0], b[1], b[2], b[3],
                               w - b[0], w - b[1], w - b[2], w - b[3], output.raw()))
    throw std::runtime_error("sensor normalization failed");
  return output;
}

image_buffer apply_white_balance(const image_buffer &input, white_balance wb, bayer_pattern cfa)
{
  const bool rgb = input.format().model == color_model::rgb;
  if(!rgb && input.format().role != channel_role::sensor)
    throw std::invalid_argument("white balance requires RGB or a mosaic");
  const auto &g = wb.gains;
  for(int c = 0; c < 3; ++c)
    if(!(g[c] > 0 && std::isfinite(g[c]))) throw std::invalid_argument("invalid white balance");
  auto output = image_buffer::allocate(input.bounds(), input.format(), input.grid());
  if(dt_hl_temperature_cpu(input.raw(), rgb ? 0 : cfa.filters(), 0, 0, 0, g[0], g[1], g[2], 1.f, output.raw()))
    throw std::runtime_error("white balance failed");
  return output;
}

sensor_image render_sensor(const prepared_stage &stage, const decoded_image &input, bool want_detail,
                           std::optional<pixel_rect> window)
{
  if(input.source != stage.image->source || stage.image->input != input_kind::bayer)
    throw std::invalid_argument("sensor input does not match edit");
  // retain the sensor origin for black levels and CFA parity. the complete
  // orientation determines which raw sites back this output window.
  auto patch = input;
  auto &facts = patch.facts;
  const grid_map full(facts.active, facts.exif_orientation);
  const auto output = window.value_or(full.bounds());
  facts.active = full.required(output).value();
  const auto cfa = facts.cfa;
  // sensor codes always enter the floating point stack as calibrated fractions
  auto mosaic = normalize_bayer(patch);
  white_balance applied;
  for(std::size_t i = 0; i < stage.steps.size(); ++i)
  {
    const auto &step = stage.steps[i];
    const auto &op = stage.image->stack[step.index];
    if((!step.produce.empty() && !std::holds_alternative<demosaic>(op.params))
       || !step.measurements.empty() || op.coverage
       || op.opacity != 1 || op.mode != DEVELOP_BLEND_NORMAL2)
      throw std::invalid_argument("unsupported sensor side output or blend");
    if(std::holds_alternative<raw_prepare>(op.params)) continue;
    if(const auto *local = std::get_if<operation_values>(&op.params))
    {
      const operation_context context{*local, input.facts.active, stage.image->working,
                                      nullptr, nullptr, &input.facts};
      mosaic = run_operation(mosaic, context, backend::cpu, memory_budget(SIZE_MAX)).pixels;
    }
    else if(const auto *wb = std::get_if<white_balance>(&op.params))
    {
      mosaic = apply_white_balance(mosaic, *wb, cfa);
      for(int c = 0; c < 3; ++c) applied.gains[c] *= wb->gains[c];
    }
    else if(std::holds_alternative<demosaic>(op.params))
    {
      const auto camera = _profile(facts);
      auto rgb = image_buffer::allocate(facts.active, step.output);
      if(dt_hl_demosaic_ppg_cpu(mosaic.raw(), cfa.filters(), 0.f, rgb.raw()))
        throw std::runtime_error("PPG demosaic failed");

      const grid_map map(facts.active, facts.exif_orientation);
      auto oriented = image_buffer::allocate(output, step.output);
      if(dt_hl_reorient_cpu(rgb.raw(), map.transpose, map.x0, map.y0, map.dx, map.dy, oriented.raw()))
        throw std::runtime_error("sensor orientation failed");

      std::optional<image_buffer> detail;
      if(want_detail)
      {
        // detail measures the camera signal before white balance (develop/masks/detail.c:128)
        const auto &g = applied.gains;
        detail = image_buffer::allocate(output, {color_model::none, channel_role::coverage});
        if(dt_hl_scharr_cpu(oriented.raw(), 1/g[0], 1/g[1], 1/g[2], detail->raw()))
          throw std::runtime_error("sensor detail extraction failed");
      }
      const auto &working = working_profile(stage.image->working);
      auto pixels = _convert(oriented, _product(_rows(working.from_xyz), _rows(camera.to_xyz)));
      return {std::move(pixels), std::move(detail), camera, i + 1};
    }
    else throw std::invalid_argument("unsupported Bayer operation");
  }
  throw std::invalid_argument("sensor stage ends before demosaic");
}

std::array<float, 3> camera_illuminant(const camera_profile &camera, white_balance effective)
{
  if(!camera.as_shot_neutral) throw std::invalid_argument("missing as-shot neutral");
  const auto &neutral = *camera.as_shot_neutral;
  const auto &g = effective.gains;
  const auto xyz = _transform(_rows(camera.to_xyz), {{neutral[0]*g[0], neutral[1]*g[1], neutral[2]*g[2]}});
  if(!(xyz.n[1] > 0)) throw std::invalid_argument("invalid scene white");
  return {float(xyz.n[0] / xyz.n[1]), 1.f, float(xyz.n[2] / xyz.n[1])};
}

image_buffer apply_calibration(const image_buffer &input, dt_colorspaces_color_profile_type_t working,
                               const calibration &params, const std::optional<white_balance> &followed_balance,
                               const camera_profile &camera)
{
  if(input.format().model != color_model::rgb) throw std::invalid_argument("calibration requires RGB");
  const auto xyz = params.illuminant ? *params.illuminant : camera_illuminant(camera, followed_balance.value());
  for(auto component : xyz)
    if(!(std::isfinite(component) && component > 0)) throw std::invalid_argument("invalid illuminant");

  // CAT16 at full adaptation (common/chromatic_adaptation.h:92,313-329).
  // fold into one linear operation, preserving negative and HDR working samples
  constexpr cmsMAT3 cat{{{{ .401288, .650173, -.051461}},
                          {{-.250268, 1.204414, .045854}},
                          {{-.002079, .048952, .953127}}}};
  const auto white = _transform(cat, {{cmsD50_XYZ()->X, 1., cmsD50_XYZ()->Z}});
  const auto origin = _transform(cat, {{xyz[0] / xyz[1], 1., xyz[2] / xyz[1]}});
  const auto &profile = working_profile(working);
  auto adapted = _product(cat, _rows(profile.to_xyz));
  for(int c = 0; c < 3; ++c)
  {
    if(!(origin.n[c] > 0)) throw std::invalid_argument("nonpositive cone response");
    for(double &value : adapted.v[c].n) value *= white.n[c] / origin.n[c];
  }
  return _convert(input, _product(_rows(profile.from_xyz), _product(_inverse(cat), adapted)));
}
}
