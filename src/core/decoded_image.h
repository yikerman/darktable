/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/grid.h"
#include "core/input_kind.h"
#include "core/lens_correction.h"
#include "core/metadata.h"
#include "core/source.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace dt
{
enum class decode_quality
{
  full,
  camera_preview
};
enum class image_decoder
{
  tiff,
  bayer,
  xtrans,
  monochrome,
  linear_raw,
  camera_jpeg,
  jpeg,
  png,
  pnm,
  pfm,
  qoi,
  rgbe,
  avif,
  heif,
  jxl,
  exr,
  webp,
  j2k,
  magick
};
enum class raw_backend
{
  tiff,
  rawspeed,
  libraw
};

struct gain_map
{
  int width, height, channels;
  float origin_x, origin_y, scale_x, scale_y;
  std::vector<float> values;
};

// a profile that replaces what a file says of its rgb samples
struct assigned_profile
{
  dt_colorspaces_color_profile_type_t type = DT_COLORSPACE_NONE;
  std::optional<pinned_asset> icc{}; // of DT_COLORSPACE_FILE
  bool operator== (const assigned_profile &) const = default;
};

// completes xyz_to_camera and as_shot_neutral for sensors with four distinct
// filters
struct fourth_channel
{
  std::array<float, 3> xyz{};
  float neutral = 0;
  bool operator== (const fourth_channel &) const = default;
};

// how a camera sees colors, from a DNG or a DCP file (DNG 1.7.1, chapter 6)
struct dng_profile
{
  // of one of up to three calibration illuminants. matrices are rows
  struct light
  {
    std::size_t index;
    double temperature;
    std::array<float, 9> color; // from XYZ to the camera
    // from the camera, balanced for the scene, to XYZ D50. rows give D50
    std::optional<std::array<float, 9>> forward{};
    // hue shifts in degrees, factors of saturation and of value. the
    // saturation varies first, then the hue
    std::vector<float> map{};
    bool operator== (const light &) const = default;
  };
  std::vector<light> lights;
  int hues = 0, saturations = 0, values = 0; // divisions of each map
  bool encoded = false; // whether a map reads and scales values as sRGB codes
  bool hdr = false;     // ProfileDynamicRange, independent of the display
  std::string name{}, signature{};
  bool operator== (const dng_profile &) const = default;
};

// how the camera of a DNG differs from its model
struct dng_camera
{
  // the decoder's standard matrix, before applying embedded calibration
  std::optional<std::array<float, 9>> standard{};
  std::array<float, 3> balance{ 1, 1, 1 };
  // for the illuminants of a profile with the same signature
  std::array<std::optional<std::array<float, 9>>, 3> calibration{};
  std::string signature{};
  std::optional<dng_profile> profile{}; // if it says more than one matrix
  // the sensor response to this white depends on the chosen profile
  std::optional<std::array<float, 2>> white_xy{};
};

struct noise_profile
{
  std::array<float, 3> a{ .0001f, .0001f, .0001f }, b{};
  bool operator== (const noise_profile &) const = default;
};

struct proportion
{
  std::int32_t width = 1, height = 1;
  proportion
  turned () const
  {
    return { height, width };
  }
  bool operator== (const proportion &) const = default;
};

struct crop_box
{
  float left, top, right, bottom;
  bool operator== (const crop_box &) const = default;
};

struct input_facts
{
  image_decoder decoder;
  decode_quality quality{};
  pixel_rect full, active;
  int exif_orientation = 1;
  std::string make{}, model{};
  float baseline_exposure = 0, camera_bias = 0, highlight_bias = 0;
  float linear_response_limit = 1;
  bool floating_raw = false;

  // absolute sensor coordinates, including optical black margins
  bayer_pattern cfa{};
  std::optional<std::array<std::uint8_t, 36>> xtrans{};
  std::array<float, 4> black{};
  float white = 65535;
  std::optional<std::array<float, 3>> as_shot_neutral{};
  std::optional<std::array<float, 9>> xyz_to_camera{};
  std::shared_ptr<const dng_camera> dng{};
  std::optional<noise_profile> dng_noise{};
  // measured columns from balanced sensor RGB to XYZ D50
  std::map<dt_colorspaces_color_profile_type_t, std::array<float, 9>>
      matrices{};

  // of samples that are no mosaic, as the file stores them. gray is rgb
  color_model samples = color_model::rgb;
  std::optional<dt_colorspaces_color_profile_type_t> cicp{};
  // what the decoder takes rgb samples for if the file has no profile
  dt_colorspaces_color_profile_type_t encoding = DT_COLORSPACE_NONE;
  std::optional<pinned_asset> embedded_profile{};
  dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_NONE;
  assigned_profile assigned{};
  raw_backend backend = raw_backend::tiff;
  float iso = 0;
  std::shared_ptr<const gain_map> pre_gain{}, post_gain{};
  std::optional<fourth_channel> fourth{};

  // left vertex of the SuperCCD diamond in the Bayer lattice
  int fuji_rotation_pos = 0;

  std::string lens{};
  float focal_length = 0, aperture = 0, focus_distance = 0,
        crop_factor = 0; // mm, f-number, m, ratio
  lens_correction correction{};
  bool shading_compensation = false;

  std::optional<crop_box> user_crop{};       // fractions of the oriented frame
  std::optional<proportion> camera_aspect{}; // in sensor orientation

  transform<space::input, space::output>
  sensor_geometry (pixel_rect frame) const;

  input_kind
  kind () const
  {
    switch (decoder)
      {
      case image_decoder::bayer:
        return fourth ? input_kind::four_color : input_kind::bayer;
      case image_decoder::xtrans:
        return input_kind::xtrans;
      case image_decoder::linear_raw:
        return input_kind::linear_raw;
      case image_decoder::monochrome:
        return input_kind::monochrome;
      default:
        return input_kind::rgb;
      }
  }
  bool
  raw () const
  {
    return kind () != input_kind::rgb;
  }
  bool
  mosaic () const
  {
    return raw () && kind () != input_kind::linear_raw;
  }
  input_traits
  traits () const
  {
    input_traits result{ kind () };
    if (result.color_sensor ())
      result.color = !xyz_to_camera     ? sensor_color::unknown
                     : !as_shot_neutral ? sensor_color::calibrated
                                        : sensor_color::as_shot;
    return result;
  }
  // the gain maps and DNG profiles of two decodings are never equal
  bool operator== (const input_facts &) const = default;
};

struct decoded_image
{
  source_id source;
  input_facts facts;
  std::variant<image_buffer, sample_buffer<std::uint16_t>> pixels;

  metadata_fields metadata{};

  // RGB is oriented. RAW retains the original sensor lattice until demosaic,
  // as integer codes or, for floating DNGs, in the first alternative.
  const image_buffer &
  rgb () const
  {
    return std::get<image_buffer> (pixels);
  }
  const sample_buffer<std::uint16_t> &
  raw () const
  {
    return std::get<sample_buffer<std::uint16_t>> (pixels);
  }
  bool
  integer_mosaic () const
  {
    return std::holds_alternative<sample_buffer<std::uint16_t>> (pixels);
  }
};

// invoked before allocating decoded samples, including peak unpacking space
using decode_admission = std::function<void (std::size_t)>;
}
