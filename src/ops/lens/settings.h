/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/interpolation.h"
#include "ir/edit_binding.h"

namespace dt::ops
{
enum class lens_method
{
  automatic,
  metadata,
  lensfun,
  manual
};
enum class lens_mode
{
  correct,
  distort
};
enum class lens_target
{
  rectilinear,
  fisheye,
  panoramic,
  equirectangular,
  orthographic,
  stereographic,
  equisolid,
  thoby
};
enum class lens_filter
{
  bilinear = int (pixel_filter::bilinear),
  bicubic = int (pixel_filter::bicubic),
  lanczos2 = int (pixel_filter::lanczos2),
  lanczos3 = int (pixel_filter::lanczos3),
  preference
};

struct lens_camera
{
  std::string maker{}, model{}, variant{};
  bool operator== (const lens_camera &) const = default;
};

struct lens_settings
{
  static constexpr auto name = "lens";
  static constexpr auto aliases = "vignette|chromatic aberrations|distortion";
  lens_method method = lens_method::automatic;
  // bit 0: TCA, bit 1: vignetting, bit 2: distortion
  std::int32_t modify_flags = 7;
  lens_mode inverse = lens_mode::correct;
  lens_target target_geom = lens_target::rectilinear;
  lens_camera camera{};
  std::string lens_maker{}, lens{};
  float focal = 0, aperture = 0, distance = 0, scale = 1;
  bool tca_override = false;
  float tca_r = 1, tca_b = 1;
  float cor_dist_ft = 1, cor_vig_ft = 1, cor_ca_r_ft = 1, cor_ca_b_ft = 1,
        scale_md = 1;
  float v_strength = 0, v_radius = .5f, v_steepness = .5f;
  lens_filter interpolation = lens_filter::preference;
  bool operator== (const lens_settings &) const = default;
};

struct lens_view
{
  bool
  monitor_codes () const
  {
    return vignette;
  }
  bool vignette = false;
};

struct camera_match
{
  lens_camera id;
  std::string maker, label, mount;
  float crop;
};

struct lens_match
{
  lens_camera camera;
  std::string maker, model, label;
  float min_focal, max_focal, min_aperture, max_aperture;
  lens_target target;
};

std::vector<camera_match> lens_cameras (const std::string &model = {});
std::vector<lens_match> lens_models (const lens_camera &camera,
                                     const std::string &model = {});
bool select_lens (lens_settings &p, const lens_match &match,
                  pixel_rect bounds);
float lens_autoscale (const lens_settings &p, pixel_rect bounds);
lens_settings resolve_lens (lens_settings p, const input_facts &facts,
                            pixel_rect bounds);
}
