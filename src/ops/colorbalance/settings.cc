/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorbalance/settings.h"
#include "ir/edit_order.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
namespace
{
using s = colorbalance_settings;
using definition = operation_definition<s>;

preset_blend
_teal_orange (bool second)
{
  using enum mask_channel;
  preset_blend blend{ .mode = DEVELOP_BLEND_AVERAGE };
  mask_group group;
  group.combine = DT_MASKS_COMBINE_PRODUCT;
  auto add = [&] (parametric band)
    {
      const mask_id id{ std::int64_t (group.members.size () + 1) };
      blend.masks.emplace (id, mask{ {}, band });
      group.members.push_back ({ id, group.combine });
    };
  // Lab a and b are signed in the mask plane, centered at zero
  if (second)
    add ({ guide::input, lab_l, { 0, .25f, 1, 1 } });
  for (const auto axis : { lab_a, lab_b })
    add ({ guide::input, axis,
           second ? std::array{ -.078125f, .0390625f, .5f, .5f }
                  : std::array{ -.5f, -.5f, .00390625f, .078125f } });
  add ({ guide::input, chroma,
         second ? std::array{ 0.f, 0.f, .05f, 1.f }
                : std::array{ 0.f, 0.f, .03f, .51f } });
  parametric h{ guide::input, lab_hue,
                second
                    ? std::array{ 100.f / 360, 177.f / 360, 286.f / 360, 1.f }
                    : std::array{ 0.f, 84.f / 360, 282.f / 360, 1.f } };
  h.bands[0].invert = second;
  if (!second)
    h.bands[1] = { { 35.f / 360, 84.f / 360, 305.f / 360, 1.f }, true };
  add (h);
  blend.coverage = mask_id{ 0 };
  mask root{ {}, std::move (group) };
  root.refine = { guide::input, 250, 2, second ? 0.f : .090000033f };
  blend.masks.emplace (*blend.coverage, std::move (root));
  return blend;
}

std::vector<field<s>>
_fields ()
{
  std::vector<field<s>> result{
    { .key = "mode",
      .value = &s::mode,
      .label = N_ ("mode"),
      .choices = { N_ ("lift, gamma, gain (ProPhoto RGB)"),
                   N_ ("slope, offset, power (ProPhoto RGB)"),
                   N_ ("lift, gamma, gain (sRGB)") },
      .tooltip = N_ ("color-grading mapping method") },
    { .key = "saturation",
      .value = &s::saturation,
      .label = N_ ("input saturation"),
      .max = 2,
      .digits = 2,
      .display_scale = 100,
      .tooltip = N_ ("saturation correction before the color balance"),
      .soft_min = .5,
      .soft_max = 1.5,
      .suffix = "%" },
    { .key = "saturation_out",
      .value = &s::saturation_out,
      .label = N_ ("output saturation"),
      .max = 2,
      .digits = 2,
      .display_scale = 100,
      .tooltip = N_ ("saturation correction after the color balance"),
      .soft_min = .5,
      .soft_max = 1.5,
      .suffix = "%" },
    { .key = "grey",
      .value = &s::grey,
      .label = N_ ("contrast fulcrum"),
      .min = .1,
      .max = 100,
      .tooltip = N_ ("adjust to match a neutral tone"),
      .suffix = "%" },
    { .key = "contrast",
      .value = &s::contrast,
      .label = N_ ("contrast"),
      .min = .01,
      .max = 1.99,
      .digits = 2,
      .display_scale = 100,
      .tooltip = N_ ("contrast"),
      .soft_min = .5,
      .soft_max = 1.5,
      .suffix = "%" }
  };
  struct range
  {
    s::grade s::*value;
    std::array<const char *, 4> keys, tooltips;
    double span;
  };
  constexpr std::array ranges{
    range{ &s::lift,
           { "lift_factor", "lift_red", "lift_green", "lift_blue" },
           { N_ ("factor of lift/offset"),
             N_ ("factor of red for lift/offset"),
             N_ ("factor of green for lift/offset"),
             N_ ("factor of blue for lift/offset") },
           .05 },
    range{ &s::gamma,
           { "gamma_factor", "gamma_red", "gamma_green", "gamma_blue" },
           { N_ ("factor of gamma/power"),
             N_ ("factor of red for gamma/power"),
             N_ ("factor of green for gamma/power"),
             N_ ("factor of blue for gamma/power") },
           .5 },
    range{ &s::gain,
           { "gain_factor", "gain_red", "gain_green", "gain_blue" },
           { N_ ("factor of gain/slope"), N_ ("factor of red for gain/slope"),
             N_ ("factor of green for gain/slope"),
             N_ ("factor of blue for gain/slope") },
           .5 }
  };
  constexpr std::array labels{ N_ ("factor"), N_ ("red"), N_ ("green"),
                               N_ ("blue") };
  for (const auto &r : ranges)
    for (std::size_t i = 0; i < labels.size (); ++i)
      result.push_back ({ .key = r.keys[i],
                          .value = [value = r.value, i] (auto &p) -> auto &
                            { return (p.*value)[i]; },
                          .label = labels[i],
                          .max = 2,
                          .digits = i == 0 ? 2u : 5u,
                          .display_scale = i == 0 ? 100. : 1.,
                          .tooltip = r.tooltips[i],
                          .soft_min = 1 - r.span,
                          .soft_max = 1 + r.span,
                          .suffix = i == 0 ? "%" : nullptr });
  return result;
}
}

extern const operation_spec colorbalance_spec
    = definition{ .label = N_ ("color balance"),
                  .model = color_model::lab,
                  .fields = _fields (),
                  .order = 41,
                  .presets
                  = { { N_ ("split-toning teal-orange (2nd instance)"),
                        { .lift = { .98f, 1.005f, 1.0005f, .995f },
                          .gamma = { 1, 1.03f, .97f, .99f },
                          .gain = { 1.2f, 1.024f, 1.03f, .97f },
                          .saturation_out = .8f },
                        {},
                        { .blend = [] { return _teal_orange (true); } } },
                      { N_ ("split-toning teal-orange (1st instance)"),
                        { .lift = { 1, .995f, .99891f, 1.005f },
                          .gamma = { 1, .985f, 1.015f, 1.00809f },
                          .gain = { .8f, .9985f, .985f, 1.015f },
                          .saturation = .9f },
                        {},
                        { .blend = [] { return _teal_orange (false); } } },
                      { N_ ("generic film"),
                        { .lift = { 1, 1.0000964f, .9999f, 1.0001f },
                          .gamma = { 1, 1.0056187f, 1.0098f, .9902f },
                          .gain = { .91f, .98363936f, .977f, 1.023f },
                          .saturation_out = .9f,
                          .grey = 4.5f,
                          .contrast = .9f } },
                      { N_ ("similar to Kodak Portra"),
                        { .lift = { 1, 1, 1.0025f, .9975f },
                          .gamma = { 1, 1, .98f, 1.02f },
                          .gain = { .91f, 1.01f, 1.01f, .99f },
                          .saturation_out = .8f,
                          .grey = 2.25f,
                          .contrast = .95f } },
                      { N_ ("similar to Kodak Ektar"),
                        { .lift = { 1, 1.005f, 1.0033333f, .995f },
                          .gamma = { 1, 1.005f, .995f, 1.005f },
                          .gain = { .89f, .94999993f, .96666664f, 1.05f },
                          .saturation_out = .9f,
                          .grey = 2.25f,
                          .contrast = .95f } },
                      { N_ ("similar to Kodachrome"),
                        { .lift = { 1, 1.005f, 1.0033333f, .995f },
                          .gamma = { 1, 1.005f, .995f, 1.005f },
                          .gain = { .82f, .94999993f, .96666664f, 1.05f },
                          .saturation = .9f,
                          .saturation_out = .85f,
                          .grey = 2.25f,
                          .contrast = .95f } } } };
}
