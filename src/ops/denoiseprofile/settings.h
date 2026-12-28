/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include <vector>

namespace dt::ops
{
enum class denoise_mode
{
  nlmeans,
  nlmeans_auto,
  wavelets,
  wavelets_auto,
  variance
};
enum class denoise_color
{
  rgb,
  yuv
};
using denoise_bands = std::array<float, 7>;
inline constexpr denoise_bands neutral_bands{
  .5f, .5f, .5f, .5f, .5f, .5f, .5f
};

struct denoiseprofile_settings
{
  static constexpr auto name = "denoiseprofile";
  std::optional<noise_profile> profile{};
  bool compensate_hilite_pres = false, wb_adaptive_anscombe = true;
  denoise_mode mode = denoise_mode::wavelets;
  float radius = 2, nbhood = 7, scattering = .3f, central_pixel_weight = .1f;
  denoise_color wavelet_color_mode = denoise_color::yuv;
  float overshooting = 1, strength = 1, shadows = 1.021034f, bias = -.3948298f;
  // all, R, G, B, luma, chroma from coarse to fine
  std::array<denoise_bands, 6> bands{ neutral_bands, neutral_bands,
                                      neutral_bands, neutral_bands,
                                      neutral_bands, neutral_bands };

  // one complete-domain threshold triple per scale, finest first
  std::optional<std::vector<std::array<float, 3>>> thresholds{};

  bool
  wavelets () const
  {
    return mode == denoise_mode::wavelets
           || mode == denoise_mode::wavelets_auto;
  }
  bool
  automatic () const
  {
    return mode == denoise_mode::nlmeans_auto
           || mode == denoise_mode::wavelets_auto;
  }
  bool operator== (const denoiseprofile_settings &) const = default;
};

struct noise_measurement
{
  const char *name;
  int iso;
  noise_profile noise;
};

enum class noise_source
{
  generic,
  measured,
  interpolated,
  embedded
};
struct noise_selection
{
  noise_source source;
  noise_profile noise;
  int iso, shift;
};
std::span<const noise_measurement> noise_profiles (const input_facts &facts);
noise_selection select_noise (const input_facts &facts, bool compensate);
denoiseprofile_settings denoiseprofile_defaults (const input_facts &facts);
denoiseprofile_settings resolve_denoise (denoiseprofile_settings p,
                                         const input_facts &facts);
}
