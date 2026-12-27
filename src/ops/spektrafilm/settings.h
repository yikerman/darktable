/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include "core/identity.h"
#include <optional>
#include <string>
namespace dt::ops
{
struct spektrafilm_settings
{
  static constexpr auto name = "spektrafilm";
  static constexpr auto aliases
      = "film simulation|analog|spectral|grain|halation|print";
  std::optional<asset_id> pack{};
  std::string film{}, paper{}, upsampling{};
  float exposure_ev = 0.0f;
  float print_exposure_ev = 0.0f;
  bool print_auto_exposure = false;
  float print_contrast = 1.0f;
  float filter_m = 0.0f;
  float filter_y = 0.0f;
  float couplers_amount = 1.0f;
  float couplers_diffusion_um = 20.0f;
  float couplers_tail_um = 200.0f;
  float couplers_tail_weight = 0.03f;
  float couplers_inhibition_same = 1.0f;
  float couplers_inhibition_inter = 1.0f;
  float preflash_exposure = 0.0f;
  float preflash_m_shift = 0.0f;
  float preflash_y_shift = 0.0f;
  bool scan_film = false;
  bool halation_on = true;
  float scatter_amount = 1.0f;
  float scatter_scale = 1.0f;
  float halation_amount = 1.0f;
  float halation_scale = 1.0f;
  float boost_ev = 0.0f;
  float boost_range = 0.3f;
  float protect_ev = 4.0f;
  bool diffusion_on = false;
  int32_t diffusion_filter_family = 0;
  float diffusion_strength = 0.5f;
  float diffusion_scale = 1.0f;
  float diffusion_warmth = 0.0f;
  bool print_diffusion_on = false;
  int32_t print_diffusion_filter_family = 0;
  float print_diffusion_strength = 0.5f;
  float print_diffusion_scale = 1.0f;
  float print_diffusion_warmth = 0.0f;
  bool grain_on = true;
  float grain_amount = 1.0f;
  float grain_blur = 1.0f;
  float grain_granularity = 1.0f;
  float grain_uniformity = 1.0f;
  float grain_sublayer_scale = 1.0f;
  float grain_density_min = 1.0f;
  float grain_dye_cloud = 1.0f;
  float film_format_mm = 36.0f;
  float output_luminance_boost = 1.0f;
  float output_scale = 1.0f;
  float grain_usm_sigma = 0.7f;
  float grain_usm_amount = 1.5f;
  float film_gamma_factor = 1.0f;
  float film_gamma_factor_fast = 1.0f;
  float film_gamma_factor_slow = 1.0f;
  float film_developer_exhaustion = 0.0f;
  float push_pull_stops = 0.0f;
  float scan_blur = 0.0f;
  float scan_usm_sigma = 0.7f;
  float scan_usm_amount = 0.7f;
  float glare_percent = 0.0f;
  float development_min = 0.0f;
  float print_development_min = 0.0f;
  bool adaptation_bandwidth = true;
  bool adaptation_surface = false;
  bool gamut_compress = true;
  float print_gamma_r = 1.0f;
  float print_gamma_g = 1.0f;
  float print_gamma_b = 1.0f;
  float grain_blur_base = 0.89f;
  bool scan_black_correction = false;
  bool scan_white_correction = false;
  float scan_black_level = 0.01f;
  float scan_white_level = 0.98f;
};
}
