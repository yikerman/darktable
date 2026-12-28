/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/export_metadata.h"

#include <filesystem>
#include <optional>
#include <string>

namespace dt
{
enum class export_format
{
  tiff,
  png,
  jpeg,
  ppm,
  pfm,
  copy,
  pdf,
  jxl,
  heif,
  webp,
  exr,
  j2k,
  avif,
  xcf
};
enum class jpeg_sampling
{
  automatic,
  yuv444,
  yuv440,
  yuv422,
  yuv420
};
enum class collision_policy
{
  skip,
  replace
};

enum class webp_hint
{
  automatic,
  picture,
  photo,
  graphic
};
enum class cinema_preset
{
  none,
  cinema2k_24,
  cinema2k_48,
  cinema4k_24
};

enum class pdf_mode
{
  image,
  draft,
  debug
};

struct pdf_page
{
  double width_points = 210 * 72. / 25.4, height_points = 297 * 72. / 25.4;
  double margin_points = 0, dpi = 300;
  bool rotate_to_fit = false;
  pdf_mode mode = pdf_mode::image;
};

struct metadata_support
{
  bool xmp = false, exif = false, iptc = false;
  bool operator== (const metadata_support &) const = default;
};

metadata_support supported_metadata (export_format format);
bool supports_masks (export_format format);

struct export_output
{
  std::filesystem::path path;
  export_format format = export_format::tiff;
  collision_policy collision = collision_policy::skip;
  metadata_fields metadata{};
  std::optional<int> quality{}, compression{};
  bool tiff_predictor = false;
  bool discard_alpha = false;
  std::optional<std::string> mask_name{};
  jpeg_sampling sampling = jpeg_sampling::automatic;
  int decoding_speed = 0;
  bool keep_profile = true;
  bool monochrome = false;
  std::optional<pdf_page> pdf{};
  webp_hint webp = webp_hint::automatic;
  cinema_preset cinema = cinema_preset::none;
  std::optional<export_metadata> selected_metadata{};
};
}
