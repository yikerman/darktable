/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/filmicrgb/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = filmicrgb_settings;

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  if (!p.enable_highlight_reconstruction)
    return {};
  // vertical wavelet passes, column counts, mask and two pairs of RGBA buffers
  return { .bytes_per_pixel = 6 * sizeof (float),
           .fixed_bytes
           = sizeof (int) * (2 + std::size_t (frame.bounds.width)),
           .managed_bytes_per_pixel = 2 * 17 * sizeof (float) };
}

extern const operation_spec filmicrgb_spec = operation_definition<s>{
  .label = N_ ("filmic rgb"),
  .model = color_model::rgb,
  .fields = {

    { .key = "white_point_source",
      .value = &s::white_point_source,
      .label = N_ ("white relative exposure"),
      .min = 0.1,
      .max = 16,
      .digits = 2,
      .tooltip
      = N_ ("number of stops between middle gray and pure white.\nthis is a "
            "reading a lightmeter would give you on the scene.\nadjust so "
            "highlights clipping is avoided"),
      .soft_min = 2,
      .soft_max = 8,
      .suffix = " EV" },
    { .key = "black_point_source",
      .value = &s::black_point_source,
      .label = N_ ("black relative exposure"),
      .min = -16,
      .max = -0.1,
      .digits = 2,
      .tooltip = N_ (
          "number of stops between middle gray and pure black.\nthis is a "
          "reading a lightmeter would give you on the scene.\nincrease to get "
          "more contrast.\ndecrease to recover more details in low-lights"),
      .soft_min = -14,
      .soft_max = -3,
      .suffix = " EV" },
    { .key = "grey_point_source",
      .value = &s::grey_point_source,
      .label = N_ ("middle gray luminance"),
      .min = 0,
      .max = 100,
      .digits = 2,
      .tooltip
      = N_ ("adjust to match the average luminance of the image's "
            "subject.\nthe value entered here will then be remapped to "
            "18.45%.\ndecrease the value to increase the overall brightness"),
      .soft_min = 0.1,
      .soft_max = 36,
      .suffix = "%" },
    { .key = "security_factor",
      .value = &s::security_factor,
      .label = N_ ("dynamic range scaling"),
      .min = -50,
      .max = 200,
      .digits = 2,
      .tooltip
      = N_ ("symmetrically increase or decrease the computed dynamic "
            "range.\nuseful to give a safety margin to extreme luminances"),
      .soft_min = -50,
      .soft_max = 50,
      .suffix = "%" },
    { .key = "enable_highlight_reconstruction",
      .value = &s::enable_highlight_reconstruction,
      .label = N_ ("enable highlight reconstruction"),
      .hidden = true },
    { .key = "reconstruct_threshold",
      .value = &s::reconstruct_threshold,
      .label = N_ ("threshold"),
      .min = -6.0,
      .max = 6.0,
      .digits = 2,
      .tooltip = N_ ("set the exposure threshold upon which\nclipped "
                     "highlights get reconstructed.\nvalues are relative to "
                     "the scene white point.\n0 EV means the threshold is the "
                     "same as the scene white point.\ndecrease to include "
                     "more areas,\nincrease to exclude more areas"),
      .suffix = " EV" },
    { .key = "reconstruct_feather",
      .value = &s::reconstruct_feather,
      .label = N_ ("transition"),
      .min = 0.25,
      .max = 6.0,
      .digits = 2,
      .tooltip
      = N_ ("soften the transition between clipped highlights and valid "
            "pixels.\ndecrease to make the transition harder and "
            "sharper,\nincrease to make the transition softer and blurrier"),
      .suffix = " EV" },
    { .key = "reconstruct_structure_vs_texture",
      .value = &s::reconstruct_structure_vs_texture,
      .label = N_ ("structure ↔ texture"),
      .min = -100.0,
      .max = 100.0,
      .digits = 2,
      .tooltip
      = N_ ("decide which reconstruction strategy to favor,\ninpainting a "
            "smooth color gradient\nor trying to recover the textured "
            "details.\n0% is an equal mix of both.\nincrease if at least one "
            "RGB channel is not clipped.\ndecrease if all RGB channels are "
            "clipped over large areas"),
      .suffix = "%" },
    { .key = "reconstruct_bloom_vs_details",
      .value = &s::reconstruct_bloom_vs_details,
      .label = N_ ("bloom ↔ reconstruct"),
      .min = -100.0,
      .max = 100.0,
      .digits = 2,
      .tooltip
      = N_ ("decide which reconstruction strategy to favor,\nblooming "
            "highlights like film does\nor trying to recover sharp "
            "details.\n0% is an equal mix of both.\nincrease if you want more "
            "details.\ndecrease if you want more blur"),
      .suffix = "%" },
    { .key = "reconstruct_grey_vs_color",
      .value = &s::reconstruct_grey_vs_color,
      .label = N_ ("gray ↔ colorful details"),
      .min = -100.0,
      .max = 100.0,
      .digits = 2,
      .tooltip = N_ ("decide which reconstruction strategy to "
                     "favor,\nrecovering monochromatic highlights\nor trying "
                     "to recover colorful highlights.\n0% is an equal mix of "
                     "both.\nincrease if you want more color.\ndecrease if "
                     "you see magenta or out-of-gamut highlights"),
      .suffix = "%" },
    { .key = "contrast",
      .value = &s::contrast,
      .label = N_ ("contrast"),
      .min = 0,
      .max = 5,
      .digits = 3,
      .tooltip = N_ ("slope of the linear part of the curve\naffects mostly "
                     "the mid-tones"),
      .soft_min = 0.5,
      .soft_max = 3 },
    { .key = "output_power",
      .value = &s::output_power,
      .label = N_ ("hardness"),
      .min = 1,
      .max = 10,
      .digits = 2,
      .tooltip = N_ (
          "equivalent to paper grade in analog.\nincrease to make highlights "
          "brighter and less compressed.\ndecrease to mute highlights") },
    { .key = "latitude",
      .value = &s::latitude,
      .label = N_ ("linear region"),
      .min = 0.01,
      .max = 99,
      .digits = 2,
      .tooltip
      = N_ ("width of the linear domain in the middle of the curve,\nincrease "
            "to get more contrast and less desaturation at extreme "
            "luminances,\ndecrease otherwise. no desaturation happens in the "
            "latitude range.\nthis has no effect on mid-tones"),
      .soft_min = 0.1,
      .soft_max = 90,
      .suffix = "%" },
    { .key = "balance",
      .value = &s::balance,
      .label = N_ ("shadows ↔ highlights balance"),
      .min = -50,
      .max = 50,
      .digits = 2,
      .tooltip = N_ ("slides the latitude along the slope\nto give more room "
                     "to shadows or highlights.\nuse it if you need to "
                     "protect the details\nat one extremity of the histogram"),
      .suffix = "%" },
    { .key = "saturation",
      .value = &s::saturation,
      .label = N_ ("highlights saturation mix"),
      .min = -200,
      .max = 200,
      .digits = 2,
      .tooltip
      = N_ ("positive values ensure saturation is kept unchanged over the "
            "whole range.\nnegative values bleach highlights at constant hue "
            "and luminance.\nzero is an equal mix of both strategies"),
      .soft_min = -50,
      .soft_max = 50,
      .suffix = "%" },
    { .key = "black_point_target",
      .value = &s::black_point_target,
      .label = N_ ("target black luminance"),
      .min = 0.000,
      .max = 20.000,
      .digits = 4,
      .tooltip = N_ ("luminance of output pure black, this should be "
                     "0%\nexcept if you want a faded look"),
      .suffix = "%" },
    { .key = "grey_point_target",
      .value = &s::grey_point_target,
      .label = N_ ("target middle gray"),
      .min = 1,
      .max = 50,
      .digits = 4,
      .tooltip
      = N_ ("middle gray value of the target display or color space.\nyou "
            "should never touch that unless you know what you are doing"),
      .suffix = "%" },
    { .key = "white_point_target",
      .value = &s::white_point_target,
      .label = N_ ("target white luminance"),
      .min = 0,
      .max = 1600,
      .digits = 4,
      .tooltip = N_ ("luminance of output pure white, this should be "
                     "100%\nexcept if you want a faded look"),
      .soft_min = 0,
      .soft_max = 100,
      .suffix = "%" },
    { .key = "version",
      .value = &s::version,
      .label = N_ ("color science"),
      .choices = { N_ ("v3 (2019)"), N_ ("v4 (2020)"), N_ ("v5 (2021)"),
                   N_ ("v6 (2022)"), N_ ("v7 (2023)") },
      .tooltip = N_ ("v3 is darktable 3.0 desaturation method, same as color "
                     "balance.\nv4 is a newer desaturation method, based on "
                     "spectral purity of light") },
    { .key = "preserve_color",
      .value = &s::preserve_color,
      .label = N_ ("preserve chrominance"),
      .choices = { N_ ("no"), N_ ("max RGB"), N_ ("luminance Y"),
                   N_ ("RGB power norm"), N_ ("RGB euclidean norm") },
      .tooltip = N_ ("ensure the original colors are preserved.\nmay "
                     "reinforce chromatic aberrations and chroma noise,\nso "
                     "ensure they are properly corrected elsewhere") },
    { .key = "highlights",
      .value = &s::highlights,
      .label = N_ ("contrast in highlights"),
      .choices = { N_ ("hard"), N_ ("soft"), N_ ("safe") },
      .tooltip = N_ ("choose the desired curvature of the filmic spline in "
                     "highlights.\nhard uses a high curvature resulting in "
                     "more tonal compression.\nsoft uses a low curvature "
                     "resulting in less tonal compression") },
    { .key = "shadows",
      .value = &s::shadows,
      .label = N_ ("contrast in shadows"),
      .choices = { N_ ("hard"), N_ ("soft"), N_ ("safe") },
      .tooltip = N_ ("choose the desired curvature of the filmic spline in "
                     "shadows.\nhard uses a high curvature resulting in more "
                     "tonal compression.\nsoft uses a low curvature resulting "
                     "in less tonal compression") },
    { .key = "custom_grey",
      .value = &s::custom_grey,
      .label = N_ ("use custom middle-gray values"),
      .tooltip
      = N_ ("enable to input custom middle-gray values.\nthis is not "
            "recommended in general.\nfix the global exposure in the exposure "
            "module instead.\ndisable to use standard 18.45% middle gray"),
      .hidden = true },
    { .key = "auto_hardness",
      .value = &s::auto_hardness,
      .label = N_ ("auto adjust hardness"),
      .tooltip = N_ (
          "enable to auto-set the look hardness depending on the scene white "
          "and black points.\nthis keeps the middle gray on the identity line "
          "and improves fast tuning.\ndisable if you want a manual control"),
      .hidden = true },
    { .key = "high_quality_reconstruction",
      .value = &s::high_quality_reconstruction,
      .label = N_ ("iterations of high-quality reconstruction"),
      .min = 0,
      .max = 10,
      .digits = 0,
      .tooltip
      = N_ ("run extra passes of chromaticity reconstruction.\nmore "
            "iterations means more color propagation from neighborhood.\nthis "
            "will be slower but will yield more neutral highlights.\nit also "
            "helps with difficult cases of magenta highlights") },
    { .key = "noise_level",
      .value = &s::noise_level,
      .label = N_ ("add noise in highlights"),
      .min = 0.0,
      .max = 6.0,
      .digits = 2,
      .tooltip
      = N_ ("add statistical noise in reconstructed highlights.\nthis avoids "
            "highlights to look too smooth\nwhen the image is noisy "
            "overall,\nso they blend with the rest of the image") },
    { .key = "noise_distribution",
      .value = &s::noise_distribution,
      .label = N_ ("type of noise"),
      .choices = { N_ ("uniform"), N_ ("gaussian"), N_ ("poissonian") },
      .tooltip = N_ ("choose the statistical distribution of noise.\nthis is "
                     "useful to match natural sensor noise pattern") },
  },
  .needs = [] (const s &p, const operation_frame &frame, output_area window)
    {
      // the count of clipped pixels in filmicrgb.c:1068 is global
      return p.enable_highlight_reconstruction ? frame.bounds : next (window);
    },
  .memory = _memory,
  .uses_target = true,
  .order = 46,
  .presets = { { N_ ("scene-referred default"), scene_filmic (0) } },
  .view = parameters<filmicrgb_view> (
      { { "mask", &filmicrgb_view::mask,
          N_ ("display highlight reconstruction mask") } }),
  .workflow = pixel_workflow::filmic,
  .preferred = [] (const preset_context &c)
    {
      return c.scene && input_traits{ c.kind }.color_sensor ()
                 ? scene_filmic (c.exposure_bias) : s{};
    }
};
}
