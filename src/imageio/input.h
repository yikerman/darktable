/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/source.h"
#include "develop/render/grid.h"

#include <functional>
#include <string>
#include <vector>

namespace dt
{
enum class decode_quality { full, camera_preview };
enum class image_decoder
{
  tiff, bayer, xtrans, camera_jpeg, jpeg, png, pnm, pfm, qoi, rgbe, avif, heif, jxl, exr, webp, j2k, magick
};
enum class raw_backend { tiff, rawspeed, libraw };

struct gain_map
{
  int width, height, channels;
  float origin_x, origin_y, scale_x, scale_y;
  std::vector<float> values;
};

struct input_facts
{
  image_decoder decoder;
  decode_quality quality;
  pixel_rect full, active;
  int exif_orientation = 1;
  std::string make, model;
  float baseline_exposure = 0, camera_bias = 0;

  // absolute sensor coordinates, including optical black margins
  bayer_pattern cfa{};
  std::optional<std::array<std::uint8_t, 36>> xtrans{};
  std::array<float, 4> black{};
  float white = 65535;
  std::optional<std::array<float, 3>> as_shot_neutral;
  std::optional<std::array<float, 9>> xyz_to_camera;
  std::uint16_t calibration_illuminant = 0;

  std::optional<dt_colorspaces_color_profile_type_t> cicp{};
  std::optional<pinned_asset> embedded_profile;
  dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_NONE;
  raw_backend backend = raw_backend::tiff;
  float iso = 0;
  std::shared_ptr<const gain_map> post_gain{};

  bool mosaic() const { return decoder == image_decoder::bayer || decoder == image_decoder::xtrans; }
};

struct decoded_image
{
  source_id source;
  input_facts facts;
  std::variant<image_buffer, sample_buffer<std::uint16_t>> pixels;

  // RGB is oriented. RAW retains the original sensor lattice until demosaic.
  const image_buffer &rgb() const { return std::get<image_buffer>(pixels); }
  const sample_buffer<std::uint16_t> &raw() const { return std::get<sample_buffer<std::uint16_t>>(pixels); }
};

pinned_asset builtin_icc(dt_colorspaces_color_profile_type_t type);
pinned_asset linear_icc(dt_colorspaces_color_profile_type_t working);

// invoked before allocating decoded samples, including peak unpacking space
using decode_admission = std::function<void(std::size_t)>;

// untagged float TIFF uses linear Rec.709, untagged integer RGB uses sRGB
decoded_image decode_source(const pinned_source &source, decode_quality quality = decode_quality::full,
                            dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_LIN_REC709,
                            const decode_admission &admit = {});
}
