/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/camera.h"

namespace dt::ops
{
using s = channelmixerrgb_settings;
using lamp = scene_illuminant;
using space = calibration_space;

static std::optional<initial_settings<s>>
_initial (const input_facts &facts)
{
  const auto original = facts.traits ();
  if (!original.color_sensor () || original.color != sensor_color::as_shot)
    return {};
  return initial_settings{ s{ .illuminant = lamp::as_shot } };
}

static void
_from_d65 (operation_fields &f)
{
  auto &source = std::get<int> (f.at ("illuminant"));
  if (source != 0 && source != 1)
    throw std::invalid_argument ("invalid illuminant");
  source = source == 0 ? 8 : 9;
  f.emplace ("adaptation", 1);
  f.emplace ("temperature", 5003.f);
  f.emplace ("tint", 1.f);
  f.emplace ("fluorescent", 2);
  f.emplace ("led", 4);
  f.emplace ("gamut", 0.f);
  f.emplace ("clip", false);
  f.emplace ("version", 2);
  f.emplace ("checker_box", std::vector<float> (8));
  f.emplace ("red_r", 1.f);
  f.emplace ("red_g", 0.f);
  f.emplace ("red_b", 0.f);
  f.emplace ("normalize_red", false);
  f.emplace ("green_r", 0.f);
  f.emplace ("green_g", 1.f);
  f.emplace ("green_b", 0.f);
  f.emplace ("normalize_green", false);
  f.emplace ("blue_r", 0.f);
  f.emplace ("blue_g", 0.f);
  f.emplace ("blue_b", 1.f);
  f.emplace ("normalize_blue", false);
  f.emplace ("saturation_r", 0.f);
  f.emplace ("saturation_g", 0.f);
  f.emplace ("saturation_b", 0.f);
  f.emplace ("normalize_saturation", false);
  f.emplace ("lightness_r", 0.f);
  f.emplace ("lightness_g", 0.f);
  f.emplace ("lightness_b", 0.f);
  f.emplace ("normalize_lightness", false);
  f.emplace ("gray_r", 0.f);
  f.emplace ("gray_g", 0.f);
  f.emplace ("gray_b", 0.f);
  f.emplace ("normalize_gray", false);
}

static std::vector<operation_definition<s>::preset>
_presets ()
{
  std::vector<operation_definition<s>::preset> result;
  s p{ .illuminant = lamp::pipeline,
       .adaptation = space::xyz,
       .clip = true,
       .normalize_gray = true };
  const auto film = [&] (const char *name, std::array<float, 3> weights)
    {
      p.gray = weights;
      result.push_back ({ name, p });
    };
  film (N_ ("monochrome | luminance-based"), { 0, 1, 0 });
  film (N_ ("monochrome | ILFORD HP5+"),
        { .25304098f, .25958747f, .48737156f });
  film (N_ ("monochrome | ILFORD DELTA 100"),
        { .24552374f, .25366007f, .50081619f });
  film (N_ ("monochrome | ILFORD DELTA 400 - 3200"),
        { .24376712f, .23613559f, .52009729f });
  film (N_ ("monochrome | ILFORD FP4+"),
        { .24149085f, .22149272f, .53701643f });
  film (N_ ("monochrome | Fuji Acros 100"), { .333f, .313f, .353f });
  p = { .illuminant = lamp::pipeline,
        .adaptation = space::rgb,
        .normalize_red = true,
        .normalize_green = true,
        .normalize_blue = true };
  result.push_back ({ N_ ("basic channel mixer"), p });
  std::swap (p.green, p.blue);
  result.push_back ({ N_ ("channel swap | swap G and B"), p });
  std::swap (p.green, p.blue);
  std::swap (p.red, p.green);
  result.push_back ({ N_ ("channel swap | swap G and R"), p });
  std::swap (p.red, p.green);
  std::swap (p.red, p.blue);
  result.push_back ({ N_ ("channel swap | swap R and B"), p });
  return result;
}

bool
calibration::adapts (const s &p)
{
  return p.adaptation != space::rgb && p.illuminant != lamp::pipeline
         && (p.illuminant != lamp::custom || p.x != float (DT_D65_X)
             || p.y != float (DT_D65_Y));
}

static std::vector<field<s>>
_fields ()
{
  return {
    { .key = "adaptation",
      .value = &s::adaptation,
      .label = N_ ("adaptation"),
      .choices
      = { N_ ("linear Bradford (ICC v4)"), N_ ("CAT16 (CIECAM16)"),
          N_ ("non-linear Bradford"), N_ ("XYZ"), N_ ("none (bypass)") } },
    { .key = "illuminant",
      .value = &s::illuminant,
      .label = N_ ("illuminant"),
      .choices
      = { N_ ("same as pipeline (D50)"), N_ ("A (incandescent)"),
          N_ ("D (daylight)"), N_ ("E (equi-energy)"), N_ ("F (fluorescent)"),
          N_ ("LED (LED light)"), N_ ("Planckian (black body)"), N_ ("custom"),
          N_ ("as shot in camera"), N_ ("custom (D65)") } },
    { .key = "fluorescent",
      .value = &s::fluorescent,
      .label = N_ ("F source"),
      .choices = { N_ ("F1 (Daylight 6430 K) - medium CRI"),
                   N_ ("F2 (Cool White 4230 K) - medium CRI"),
                   N_ ("F3 (White 3450 K) - medium CRI"),
                   N_ ("F4 (Warm White 2940 K) - medium CRI"),
                   N_ ("F5 (Daylight 6350 K) - medium CRI"),
                   N_ ("F6 (Lite White 4150 K) - medium CRI"),
                   N_ ("F7 (D65 simulator 6500 K) - high CRI"),
                   N_ ("F8 (D50 simulator 5000 K) - high CRI"),
                   N_ ("F9 (Cool White Deluxe 4150 K) - high CRI"),
                   N_ ("F10 (Tuned RGB 5000 K) - low CRI"),
                   N_ ("F11 (Tuned RGB 4000 K) - low CRI"),
                   N_ ("F12 (Tuned RGB 3000 K) - low CRI") } },
    { .key = "led",
      .value = &s::led,
      .label = N_ ("LED source"),
      .choices
      = { N_ ("B1 (Blue 2733 K)"), N_ ("B2 (Blue 2998 K)"),
          N_ ("B3 (Blue 4103 K)"), N_ ("B4 (Blue 5109 K)"),
          N_ ("B5 (Blue 6598 K)"), N_ ("BH1 (Blue-Red hybrid 2851 K)"),
          N_ ("RGB1 (RGB 2840 K)"), N_ ("V1 (Violet 2724 K)"),
          N_ ("V2 (Violet 4070 K)") } },
    { .key = "temperature",
      .value = &s::temperature,
      .label = N_ ("temperature"),
      .min = 1667,
      .max = 25000,
      .digits = 0,
      .soft_min = 3000,
      .soft_max = 7000,
      .suffix = " K",
      .reciprocal_step = 1e-6 },
    { "tint", &s::tint, N_ ("tint"), .135, 2.326, 0, 3 },
    { .key = "x",
      .value = &s::x,
      .label = N_ ("x chromaticity"),
      .min = 0,
      .max = 1,
      .digits = 5,
      .hidden = true },
    { .key = "y",
      .value = &s::y,
      .label = N_ ("y chromaticity"),
      .min = 0,
      .max = 1,
      .digits = 5,
      .hidden = true },
    { "gamut",
      &s::gamut,
      N_ ("gamut compression"),
      0,
      12,
      0,
      2,
      {},
      1,
      nullptr,
      0,
      4 },
    { "clip", &s::clip, N_ ("clip negative RGB from gamut") },
    { "red_r", [] (auto &p) -> auto & { return p.red[0]; }, N_ ("input R"), -2,
      2, 0, 3 },
    { "red_g", [] (auto &p) -> auto & { return p.red[1]; }, N_ ("input G"), -2,
      2, 0, 3 },
    { "red_b", [] (auto &p) -> auto & { return p.red[2]; }, N_ ("input B"), -2,
      2, 0, 3 },
    { "normalize_red", &s::normalize_red, N_ ("normalize channels") },
    { "green_r", [] (auto &p) -> auto & { return p.green[0]; }, N_ ("input R"),
      -2, 2, 0, 3 },
    { "green_g", [] (auto &p) -> auto & { return p.green[1]; }, N_ ("input G"),
      -2, 2, 0, 3 },
    { "green_b", [] (auto &p) -> auto & { return p.green[2]; }, N_ ("input B"),
      -2, 2, 0, 3 },
    { "normalize_green", &s::normalize_green, N_ ("normalize channels") },
    { "blue_r", [] (auto &p) -> auto & { return p.blue[0]; }, N_ ("input R"),
      -2, 2, 0, 3 },
    { "blue_g", [] (auto &p) -> auto & { return p.blue[1]; }, N_ ("input G"),
      -2, 2, 0, 3 },
    { "blue_b", [] (auto &p) -> auto & { return p.blue[2]; }, N_ ("input B"),
      -2, 2, 0, 3 },
    { "normalize_blue", &s::normalize_blue, N_ ("normalize channels") },
    { "saturation_r",
      [] (auto &p) -> auto & { return p.saturation[0]; },
      N_ ("input R"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      -1,
      1 },
    { "saturation_g",
      [] (auto &p) -> auto & { return p.saturation[1]; },
      N_ ("input G"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      -1,
      1 },
    { "saturation_b",
      [] (auto &p) -> auto & { return p.saturation[2]; },
      N_ ("input B"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      -1,
      1 },
    { "normalize_saturation", &s::normalize_saturation,
      N_ ("normalize channels") },
    { "lightness_r",
      [] (auto &p) -> auto & { return p.lightness[0]; },
      N_ ("input R"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      -1,
      1 },
    { "lightness_g",
      [] (auto &p) -> auto & { return p.lightness[1]; },
      N_ ("input G"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      -1,
      1 },
    { "lightness_b",
      [] (auto &p) -> auto & { return p.lightness[2]; },
      N_ ("input B"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      -1,
      1 },
    { "normalize_lightness", &s::normalize_lightness,
      N_ ("normalize channels") },
    { "gray_r",
      [] (auto &p) -> auto & { return p.gray[0]; },
      N_ ("input R"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      0,
      1 },
    { "gray_g",
      [] (auto &p) -> auto & { return p.gray[1]; },
      N_ ("input G"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      0,
      1 },
    { "gray_b",
      [] (auto &p) -> auto & { return p.gray[2]; },
      N_ ("input B"),
      -2,
      2,
      0,
      3,
      {},
      1,
      nullptr,
      0,
      1 },
    { "normalize_gray", &s::normalize_gray, N_ ("normalize channels") },
    { .key = "version",
      .value = &s::version,
      .label = N_ ("saturation algorithm"),
      .choices = { N_ ("version 1 (2020)"), N_ ("version 2 (2021)"),
                   N_ ("version 3 (Apr 2021)") } },
    { .key = "checker_box",
      .value = &s::checker_box,
      .label = N_ ("color checker corners"),
      .hidden = true }
  };
}

static bool
_valid (const s &p)
{
  if (!usable_light (p.x, p.y)
      || !std::ranges::all_of (p.checker_box,
                               [] (float v) { return v >= 0 && v <= 1; }))
    return false;
  if (p.illuminant == lamp::as_shot || p.illuminant == lamp::custom
      || p.adaptation == space::rgb)
    return true;
  const auto [x, y] = calibration::light (p);
  if (p.adaptation == space::xyz)
    return x > 0 && y > 0 && x + y < 1;
  if (p.adaptation == space::cat16)
    return usable_light (x, y);
  // Bradford divides by the cone responses and raises the blue ratio to a
  // fractional power
  return std::ranges::all_of (calibration::bradford_cones,
                              [&] (const auto &cone)
                                {
                                  return cone[0] * x + cone[1] * y
                                             + cone[2] * (1 - x - y)
                                         > y * 0x1p-12;
                                });
}

extern const operation_spec channelmixerrgb_spec = operation_definition<s>{
  .label = N_ ("color calibration"),
  .model = color_model::rgb,
  .fields = _fields (),
  .valid = _valid,
  .order = 28.5,
  .initial = _initial,
  .lacks =
      [] (const s &p, const input_traits &original)
    {
      return p.illuminant == lamp::as_shot
                     && original.color != sensor_color::as_shot
                 ? N_ ("the white balance of a raw file")
                 : nullptr;
    },
  .unique = calibration::adapts,
  .reading = reading_domain::summary,
  .presets = _presets (),
  .upgrades = { _from_d65 },
  .scene_workflow_preset = true
};
}
