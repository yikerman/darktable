/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/denoiseprofile/settings.h"
#include "ir/operation_definition.hpp"
#include "ir/request.h"
#include "ops/denoiseprofile/search.h"

#include <algorithm>

namespace dt::ops
{
namespace
{
using s = denoiseprofile_settings;
input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  if (p.mode == denoise_mode::variance)
    return next (window);
  if (p.wavelets ())
    {
      // a five-tap filter at level k reaches 2 * 2^k samples farther
      if (p.thresholds)
        return around (window, 2 * ((1 << p.thresholds->size ()) - 1), frame);
      return frame.bounds;
    }
  const auto resolved = resolve_denoise (p, *frame.facts);
  int reach = 0;
  for (bool preview : { false, true })
    {
      const denoise_search search (resolved, frame.scale, preview);
      reach = std::max (
          reach, search.patch + search.offset (search.radius, search.radius));
    }
  return around (window, reach, frame);
}

operation_memory
_memory (const s &p, const operation_frame &frame)
{
  constexpr std::size_t pixel = 4 * sizeof (float);
  if (p.wavelets () || p.mode == denoise_mode::variance)
    {
      // sum_channels uses one partial reduction per row or column
      const std::size_t reduction
          = 3 * sizeof (float)
            * (std::max (frame.bounds.width, frame.bounds.height) + 1);
      return { .fixed_bytes = 2 * reduction + 7 * 3 * sizeof (float),
               .managed_bytes_per_pixel = p.wavelets () ? 3 * pixel : pixel };
    }
  const denoise_search search (resolve_denoise (p, *frame.facts), frame.scale,
                               false);
  // one offset at a time per 64x32 block, with the patch halo on distance
  const std::size_t diameter = search.patch * 2, side = 2 * search.radius + 1;
  const auto block = [=] (std::size_t width)
    {
      return sizeof (float)
             * (5 * width * 32 + (width + diameter) * (64 + diameter));
    };
  return { (block (1) + 31) / 32, block (64) + side * side * 2 * sizeof (int),
           2 * pixel };
}

std::vector<float>
_save (const std::optional<noise_profile> &profile)
{
  if (!profile)
    return {};
  auto [a, b] = *profile;
  return { a[0], a[1], a[2], b[0], b[1], b[2] };
}

bool
_load (const std::vector<float> &values, std::optional<noise_profile> &profile)
{
  if (values.empty ())
    return true;
  if (values.size () != 6 || values[1] <= 0)
    return false;
  profile = noise_profile{ { values[0], values[1], values[2] },
                           { values[3], values[4], values[5] } };
  return true;
}

std::vector<field<s>>
_fields ()
{
  std::vector<field<s>> fields{
    { .key = "profile",
      .value = { &s::profile, _save, _load },
      .label = N_ ("profile"),
      .tooltip = N_ ("profile used for variance stabilization"),
      .hidden = true },
    { .key = "compensate_hilite_pres",
      .value = &s::compensate_hilite_pres,
      .label = N_ ("compensate highlight preservation"),
      .tooltip
      = N_ ("if enabled, reduces the ISO used for denoise\nby the factor of "
            "the camera's hidden exposure\nbias used in HDR / highlight "
            "preservation /\ndynamic range / HLG tone modes."),
      .hidden = true },
    { .key = "wb_adaptive_anscombe",
      .value = &s::wb_adaptive_anscombe,
      .label = N_ ("whitebalance-adaptive transform"),
      .tooltip
      = N_ ("adapt denoising according to the\nwhite balance "
            "coefficients.\nshould be enabled on a first instance\nfor better "
            "denoising.\nshould be disabled if an earlier instance\nhas been "
            "used with a color blending mode."),
      .hidden = true },
    { .key = "mode",
      .value = &s::mode,
      .label = N_ ("mode"),
      .choices
      = { N_ ("non-local means"), N_ ("non-local means auto"), N_ ("wavelets"),
          N_ ("wavelets auto"), N_ ("compute variance") },
      .tooltip = N_ (
          "method used in the denoising core.\nnon-local means works best for "
          "`lightness' blending,\nwavelets work best for `color' blending"),
      .hidden = true },
    { .key = "radius",
      .value = &s::radius,
      .label = N_ ("patch size"),
      .max = 12,
      .digits = 0,
      .tooltip = N_ ("radius of the patches to match.\nincrease for more "
                     "sharpness on strong edges, and better denoising of "
                     "smooth areas.\nif details are oversmoothed, reduce this "
                     "value or increase the central pixel weight slider."),
      .soft_max = 8 },
    { .key = "nbhood",
      .value = &s::nbhood,
      .label = N_ ("search radius"),
      .min = 1,
      .max = 30,
      .digits = 0,
      .tooltip = N_ (
          "emergency use only: radius of the neighborhood to search patches "
          "in. increase for better denoising performance, but watch the long "
          "runtimes! large radii can be very slow. you have been warned") },
    { .key = "scattering",
      .value = &s::scattering,
      .label = N_ ("scattering"),
      .max = 20,
      .tooltip = N_ ("scattering of the neighborhood to search patches "
                     "in.\nincrease for better coarse-grain noise "
                     "reduction.\ndoes not affect execution time."),
      .soft_max = 1 },
    { .key = "central_pixel_weight",
      .value = &s::central_pixel_weight,
      .label = N_ ("central pixel weight"),
      .max = 10,
      .tooltip = N_ ("increase the weight of the central pixel\nof the patch "
                     "in the patch comparison.\nuseful to recover details "
                     "when patch size\nis quite big."),
      .soft_max = 1 },
    { .key = "wavelet_color_mode",
      .value = &s::wavelet_color_mode,
      .label = N_ ("color mode"),
      .choices = { N_ ("RGB"), N_ ("Y0U0V0") },
      .tooltip = N_ ("color representation used within the algorithm.\nRGB "
                     "keeps the RGB channels separated,\nwhile Y0U0V0 combine "
                     "the channels to\ndenoise chroma and luma separately.") },
    { .key = "overshooting",
      .value = &s::overshooting,
      .label = N_ ("adjust autoset parameters"),
      .min = .001,
      .max = 1000,
      .tooltip
      = N_ ("controls the way parameters are autoset.\nincrease if shadows "
            "are not denoised enough\nor if chroma noise remains.\nthis can "
            "happen if your image is underexposed."),
      .soft_max = 4 },
    { .key = "strength",
      .value = &s::strength,
      .label = N_ ("strength"),
      .min = .001,
      .max = 1000,
      .digits = 3,
      .tooltip = N_ ("finetune denoising strength"),
      .soft_max = 4 },
    { .key = "shadows",
      .value = &s::shadows,
      .label = N_ ("preserve shadows"),
      .max = 1.8,
      .tooltip = N_ ("finetune shadows denoising.\ndecrease to denoise more "
                     "aggressively\ndark areas of the image.") },
    { .key = "bias",
      .value = &s::bias,
      .label = N_ ("bias correction"),
      .min = -1000,
      .max = 100,
      .tooltip = N_ ("correct color cast in shadows.\ndecrease if shadows are "
                     "too purple.\nincrease if shadows are too green."),
      .soft_min = -10,
      .soft_max = 10 }
  };
  constexpr std::array keys{ "all", "red", "green", "blue", "luma", "chroma" };
  for (std::size_t i = 0; i < keys.size (); ++i)
    fields.push_back ({ .key = keys[i],
                        .value = [i] (auto &p) -> auto &
                          { return p.bands[i]; },
                        .label = keys[i],
                        .hidden = true });
  return fields;
}

bool
_valid (const s &p)
{
  for (const auto &band : p.bands)
    for (const float y : band)
      if (y < -1 || y > 2)
        return false;
  return true;
}

s
_chroma ()
{
  s p{
    .radius = 1, .scattering = 0, .strength = 1.2f, .shadows = 0, .bias = 0
  };
  p.bands[4].fill (0);
  return p;
}
}

extern const operation_spec denoiseprofile_spec = operation_definition<s>{
  .label = N_ ("denoise (profiled)"),
  .model = color_model::rgb,
  .fields = _fields (),
  .needs = _needs,
  .memory = _memory,
  .analysis
  = [] (const s &p,
        const operation_frame &frame) -> std::optional<analysis_memory>
    {
      if (!p.wavelets ())
        return {};
      auto band = _memory (p, frame);
      // fine and coarse are the only live signals during measurement
      band.managed_bytes_per_pixel = 2 * 4 * sizeof (float);
      return analysis_memory{ band, 7 * 3 * sizeof (float) };
    },
  .valid = _valid,
  .order = 9,
  .presets = { { N_ ("wavelets: chroma only"), _chroma () } },
  .sensor_denoise = true,
  .purpose_variant = [] (const s &p, render_purpose)
    { return !p.wavelets () && p.mode != denoise_mode::variance; }
};
}
