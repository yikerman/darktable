/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/operation_definition.hpp"
#include "ops/agx/curve.h"
#include <numbers>

namespace dt::ops
{
void
agx_primaries::set_from_above ()
{
  boost = reversal = 1;
  outset = inset;
  unrotation = rotation;
}

agx_primaries
agx_primaries::neutral ()
{
  agx_primaries p{ .inset = {}, .rotation = {} };
  p.set_from_above ();
  return p;
}

agx_primaries
agx_primaries::smooth ()
{
  constexpr float degree = std::numbers::pi_v<float> / 180;
  agx_primaries p{ .base = agx_base::working,
                   .inset = { .1f, .1f, .15f },
                   .rotation = { 2 * degree, -degree, -3 * degree } };
  p.set_from_above ();
  p.boost = 0;
  return p;
}

using s = agx_settings;

static std::vector<operation_definition<s>::preset>
_presets ()
{
  s blender{ .shoulder_power = 1.5f, .gamma = 2.4f };
  blender.contrast = 2.4f * agx_compensation (blender.gamma, blender.pivot_y);
  auto punchy = blender;
  punchy.brightness = 1.f / (1.35f * 1.35f);
  punchy.saturation = 1.4f;
  return { { N_ ("unmodified base primaries"),
             { .primaries = agx_primaries::neutral () } },
           { N_ ("blender-like|base"), blender },
           { N_ ("blender-like|punchy"), punchy },
           { N_ ("sigmoid-like|default"),
             { .contrast = 3.07f,
               .shoulder_power = 3.71f,
               .toe_power = 1.4f,
               .preserve_hue = 1 } },
           { N_ ("sigmoid-like|smooth"),
             { .contrast = 2.98f,
               .shoulder_power = 3.02f,
               .toe_power = 1.61f,
               .preserve_hue = 0,
               .primaries = agx_primaries::smooth () } },
           { N_ ("scene-referred default"), {} },
           { N_ ("smooth"), { .primaries = agx_primaries::smooth () } } };
}

extern const operation_spec agx_spec = operation_definition<s>{
  .label = N_ ("AgX"),
  .model = color_model::rgb,
  .fields
  = { { .key = "range_white_relative_ev",
        .value = &s::white_ev,
        .label = N_ ("white relative exposure"),
        .min = 0.1,
        .max = 20,
        .tooltip = N_ ("relative exposure above mid-gray (white point)"),
        .soft_min = 1,
        .soft_max = 10,
        .suffix = " EV" },
      { .key = "range_black_relative_ev",
        .value = &s::black_ev,
        .label = N_ ("black relative exposure"),
        .min = -20,
        .max = -0.1,
        .tooltip = N_ ("relative exposure below mid-gray (black point)"),
        .soft_max = -1,
        .suffix = " EV" },
      { .key = "dynamic_range_scaling",
        .value = &s::scaling,
        .label = N_ ("dynamic range scaling"),
        .min = -0.5,
        .max = 2,
        .display_scale = 100,
        .tooltip
        = N_ ("symmetrically increase or decrease the computed dynamic range"),
        .soft_max = 0.5,
        .suffix = "%" },
      { .key = "curve_pivot_x",
        .value = &s::pivot_x,
        .label = N_ ("pivot relative exposure"),
        .tooltip
        = N_ ("set the pivot's input exposure in EV relative to mid-gray"),
        .suffix = " EV" },
      { .key = "curve_pivot_y_linear_output",
        .value = &s::pivot_y,
        .label = N_ ("pivot target output"),
        .display_scale = 100,
        .tooltip = N_ ("darken or brighten the pivot (linear output power)"),
        .suffix = "%" },
      { .key = "curve_contrast_around_pivot",
        .value = &s::contrast,
        .label = N_ ("contrast"),
        .min = 0.1,
        .max = 10,
        .tooltip = N_ ("slope of the linear section around the pivot"),
        .soft_max = 5 },
      { .key = "curve_shoulder_power",
        .value = &s::shoulder_power,
        .label = N_ ("shoulder power"),
        .max = 10,
        .tooltip = N_ ("contrast in highlights"),
        .soft_min = 1,
        .soft_max = 5 },
      { .key = "curve_toe_power",
        .value = &s::toe_power,
        .label = N_ ("toe power"),
        .max = 10,
        .tooltip = N_ ("contrast in shadows"),
        .soft_min = 1,
        .soft_max = 5 },
      { .key = "curve_linear_ratio_above_pivot",
        .value = &s::above,
        .label = N_ ("shoulder start"),
        .display_scale = 100,
        .tooltip = N_ ("length to keep curve linear above the pivot"),
        .suffix = "%" },
      { .key = "curve_target_display_white_ratio",
        .value = &s::white,
        .label = N_ ("target white"),
        .min = 0.2,
        .display_scale = 100,
        .tooltip
        = N_ ("max linear output power, relative to the peak of the output"),
        .soft_min = 0.5,
        .suffix = "%" },
      { .key = "hdr_purity",
        .value = &s::hdr_purity,
        .label = N_ ("HDR purity"),
        .digits = 0,
        .display_scale = 100,
        .tooltip
        = N_ ("for HDR output, how much of the extra saturation and hue shift "
              "from extending the highlights to the peak is kept"),
        .suffix = "%" },
      { .key = "curve_linear_ratio_below_pivot",
        .value = &s::below,
        .label = N_ ("toe start"),
        .display_scale = 100,
        .tooltip = N_ ("length to keep curve linear below the pivot"),
        .suffix = "%" },
      { .key = "curve_target_display_black_ratio",
        .value = &s::black,
        .label = N_ ("target black"),
        .max = 0.15,
        .display_scale = 100,
        .tooltip = N_ ("raise for a faded look"),
        .soft_max = 0.025,
        .suffix = "%" },
      { .key = "auto_gamma",
        .value = &s::auto_gamma,
        .label = N_ ("keep the pivot on the diagonal"),
        .tooltip
        = N_ ("adjusts the gamma automatically to keep the curve S-shaped") },
      { .key = "curve_gamma",
        .value = &s::gamma,
        .label = N_ ("curve y gamma"),
        .min = 0.01,
        .max = 100,
        .tooltip = N_ ("shift the representation of the pivot along the y "
                       "axis without changing the pivot output"),
        .soft_min = 1,
        .soft_max = 5 },
      { .key = "look_slope",
        .value = &s::slope,
        .label = N_ ("slope"),
        .max = 10,
        .tooltip = N_ ("decrease or increase contrast and brightness"),
        .soft_max = 2 },
      { .key = "look_lift",
        .value = &s::lift,
        .label = N_ ("lift"),
        .min = -1,
        .tooltip = N_ ("deepen or lift shadows"),
        .soft_min = -0.5,
        .soft_max = 0.5 },
      { .key = "look_brightness",
        .value = &s::brightness,
        .label = N_ ("brightness"),
        .max = 100,
        .tooltip = N_ ("increase or decrease brightness"),
        .soft_max = 2 },
      { .key = "look_saturation",
        .value = &s::saturation,
        .label = N_ ("saturation"),
        .max = 10,
        .display_scale = 100,
        .tooltip = N_ ("decrease or increase saturation"),
        .soft_max = 2,
        .suffix = "%" },
      { .key = "look_original_hue_mix_ratio",
        .value = &s::preserve_hue,
        .label = N_ ("preserve hue"),
        .display_scale = 100,
        .tooltip = N_ ("increase to bring hues closer to the original"),
        .suffix = "%" },
      { .key = "base_primaries",
        .value = [] (auto &p) -> auto & { return p.primaries.base; },
        .label = N_ ("base primaries"),
        .choices = { N_ ("output profile"), N_ ("working profile"), "Rec2020",
                     "Display P3", N_ ("Adobe RGB (compatible)"), "sRGB" },
        .tooltip = N_ ("color space primaries to use as the base for below "
                       "adjustments") },
      { .key = "disable_primaries_adjustments",
        .value = [] (auto &p) -> auto & { return p.primaries.disabled; },
        .label = N_ ("disable adjustments"),
        .tooltip = N_ ("disable purity adjustments and rotations, only "
                       "applying the curve") },
      { .key = "red_inset",
        .value = [] (auto &p) -> auto & { return p.primaries.inset[0]; },
        .label = N_ ("red attenuation"),
        .max = 0.99,
        .display_scale = 100,
        .tooltip = N_ ("increase to desaturate reds in highlights faster"),
        .suffix = "%" },
      { .key = "red_rotation",
        .value = [] (auto &p) -> auto & { return p.primaries.rotation[0]; },
        .label = N_ ("red rotation"),
        .min = -0.5236,
        .max = 0.5236,
        .digits = 1,
        .display_scale = 180 / std::numbers::pi,
        .tooltip
        = N_ ("shift the red primary towards yellow (+) or magenta (-)"),
        .suffix = "°" },
      { .key = "green_inset",
        .value = [] (auto &p) -> auto & { return p.primaries.inset[1]; },
        .label = N_ ("green attenuation"),
        .max = 0.99,
        .display_scale = 100,
        .tooltip = N_ ("increase to desaturate greens in highlights faster"),
        .suffix = "%" },
      { .key = "green_rotation",
        .value = [] (auto &p) -> auto & { return p.primaries.rotation[1]; },
        .label = N_ ("green rotation"),
        .min = -0.5236,
        .max = 0.5236,
        .digits = 1,
        .display_scale = 180 / std::numbers::pi,
        .tooltip
        = N_ ("shift the green primary towards cyan (+) or yellow (-)"),
        .suffix = "°" },
      { .key = "blue_inset",
        .value = [] (auto &p) -> auto & { return p.primaries.inset[2]; },
        .label = N_ ("blue attenuation"),
        .max = 0.99,
        .display_scale = 100,
        .tooltip = N_ ("increase to desaturate blues in highlights faster"),
        .suffix = "%" },
      { .key = "blue_rotation",
        .value = [] (auto &p) -> auto & { return p.primaries.rotation[2]; },
        .label = N_ ("blue rotation"),
        .min = -0.5236,
        .max = 0.5236,
        .digits = 1,
        .display_scale = 180 / std::numbers::pi,
        .tooltip
        = N_ ("shift the blue primary towards magenta (+) or cyan (-)"),
        .suffix = "°" },
      { .key = "completely_reverse_primaries",
        .value = [] (auto &p) -> auto & { return p.primaries.reverse; },
        .label = N_ ("reverse all"),
        .tooltip = N_ ("completely restore purity, undo all rotations, and "
                       "hide the controls below") },
      { .key = "master_outset_ratio",
        .value = [] (auto &p) -> auto & { return p.primaries.boost; },
        .label = N_ ("master purity boost"),
        .max = 2,
        .display_scale = 100,
        .tooltip = N_ ("overall purity boost"),
        .suffix = "%" },
      { .key = "master_unrotation_ratio",
        .value = [] (auto &p) -> auto & { return p.primaries.reversal; },
        .label = N_ ("master rotation reversal"),
        .max = 2,
        .display_scale = 100,
        .tooltip = N_ ("overall unrotation ratio"),
        .suffix = "%" },
      { .key = "red_outset",
        .value = [] (auto &p) -> auto & { return p.primaries.outset[0]; },
        .label = N_ ("red purity boost"),
        .max = 0.99,
        .display_scale = 100,
        .tooltip
        = N_ ("restore the purity of red, mostly in midtones and shadows"),
        .suffix = "%" },
      { .key = "red_unrotation",
        .value = [] (auto &p) -> auto & { return p.primaries.unrotation[0]; },
        .label = N_ ("red reverse rotation"),
        .min = -0.5236,
        .max = 0.5236,
        .digits = 1,
        .display_scale = 180 / std::numbers::pi,
        .tooltip = N_ ("reverse the color shift in reds"),
        .suffix = "°" },
      { .key = "green_outset",
        .value = [] (auto &p) -> auto & { return p.primaries.outset[1]; },
        .label = N_ ("green purity boost"),
        .max = 0.99,
        .display_scale = 100,
        .tooltip
        = N_ ("restore the purity of green, mostly in midtones and shadows"),
        .suffix = "%" },
      { .key = "green_unrotation",
        .value = [] (auto &p) -> auto & { return p.primaries.unrotation[1]; },
        .label = N_ ("green reverse rotation"),
        .min = -0.5236,
        .max = 0.5236,
        .digits = 1,
        .display_scale = 180 / std::numbers::pi,
        .tooltip = N_ ("reverse the color shift in greens"),
        .suffix = "°" },
      { .key = "blue_outset",
        .value = [] (auto &p) -> auto & { return p.primaries.outset[2]; },
        .label = N_ ("blue purity boost"),
        .max = 0.99,
        .display_scale = 100,
        .tooltip
        = N_ ("restore the purity of blue, mostly in midtones and shadows"),
        .suffix = "%" },
      { .key = "blue_unrotation",
        .value = [] (auto &p) -> auto & { return p.primaries.unrotation[2]; },
        .label = N_ ("blue reverse rotation"),
        .min = -0.5236,
        .max = 0.5236,
        .digits = 1,
        .display_scale = 180 / std::numbers::pi,
        .tooltip = N_ ("reverse the color shift in blues"),
        .suffix = "°" } },
  .uses_target = true,
  .order = 45.5,
  .presets = _presets (),
  .workflow = pixel_workflow::agx
};
}
