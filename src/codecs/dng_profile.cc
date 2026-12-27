/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/dng_profile.h"

#include <exiv2/exiv2.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace dt
{
// McCamy's approximation, as in common/exif.cc:1160
double
dng_temperature (double x, double y)
{
  const double n = (x - .3320) / (.1858 - y);
  const double t = 449 * n * n * n + 3525 * n * n + 6823.3 * n + 5520.33;
  return std::isfinite (t) ? std::clamp (t, 1000., 50000.) : 50000;
}

namespace
{
using matrix = std::array<float, 9>;
constexpr double d65_temperature = 6500;

struct directory
{
  const Exiv2::ExifData &tags;
  Exiv2::ByteOrder order;

  const Exiv2::Exifdatum *
  find (std::uint16_t id) const
  {
    const auto it = tags.findKey (Exiv2::ExifKey (id, "Image"));
    return it == tags.end () || !it->count () ? nullptr : &*it;
  }
  std::vector<Exiv2::byte>
  data (std::uint16_t id) const
  {
    const auto *tag = find (id);
    if (!tag || tag->typeId () != Exiv2::undefined)
      throw std::invalid_argument ("invalid DNG profile data");
    std::vector<Exiv2::byte> bytes (tag->size ());
    tag->copy (bytes.data (), order);
    return bytes;
  }
  std::int64_t
  integer (std::uint16_t id) const
  {
    const auto *tag = find (id);
    return tag ? tag->toInt64 () : 0;
  }
  std::string
  text (std::uint16_t id) const
  {
    const auto *tag = find (id);
    auto value = tag ? tag->toString () : std::string ();
    value.resize (std::min (value.find ('\0'), value.size ()));
    return value;
  }
  // empty unless it has this number of finite values
  std::vector<float>
  numbers (std::uint16_t id, std::size_t count) const
  {
    const auto *tag = find (id);
    if (!tag || tag->count () != count)
      return {};
    std::vector<float> values (count);
    for (std::size_t i = 0; i < count; ++i)
      values[i] = tag->toFloat (i);
    if (!std::ranges::all_of (values,
                              [] (float v) { return std::isfinite (v); }))
      return {};
    return values;
  }
  std::optional<matrix>
  invertible (std::uint16_t id) const
  {
    const auto m = numbers (id, 9);
    if (m.empty ()
        || !(std::abs (m[0] * (m[4] * m[8] - m[5] * m[7])
                       - m[1] * (m[3] * m[8] - m[5] * m[6])
                       + m[2] * (m[3] * m[7] - m[4] * m[6]))
             > 1e-6f))
      return {};
    matrix result;
    std::ranges::copy (m, result.begin ());
    return result;
  }
};

// the tags of the three calibration illuminants
constexpr std::uint16_t illuminants[]{ 50778, 50779, 52529 },
    illuminant_data[]{ 52533, 52534, 52535 },
    color_matrices[]{ 50721, 50722, 52531 },
    camera_calibrations[]{ 50723, 50724, 52530 },
    forward_matrices[]{ 50964, 50965, 52532 },
    hue_sat_maps[]{ 50938, 50939, 52537 };
constexpr std::uint16_t analog_balance = 50727, map_dimensions = 50937,
                        map_encoding = 51107, profile_name = 50936,
                        dynamic_range = 52551, camera_signature = 50931,
                        profile_signature = 50932;

// DNG 1.7.1 pp. 84-85. Rational values inside UNDEFINED tags retain
// the byte order of the original file
std::array<double, 2>
_custom_light (const directory &tags, std::size_t index)
{
  const auto data = tags.data (illuminant_data[index]);
  if (data.size () < 2)
    throw std::invalid_argument ("missing DNG illuminant data");
  const auto value = [&] (std::size_t offset)
    {
      const auto [num, den]
          = Exiv2::getURational (data.data () + offset, tags.order);
      if (!den)
        throw std::invalid_argument ("invalid DNG illuminant rational");
      return double (num) / den;
    };
  const auto type = Exiv2::getUShort (data.data (), tags.order);
  if (type == 0 && data.size () == 18)
    {
      const auto x = value (2), y = value (10);
      if (!(x > 0 && y > 0 && x + y <= 1))
        throw std::invalid_argument ("invalid DNG illuminant coordinates");
      return { x, y };
    }
  if (type != 1 || data.size () < 22)
    throw std::invalid_argument ("unsupported DNG illuminant data");
  const std::size_t count = Exiv2::getULong (data.data () + 2, tags.order);
  if (count < 2 || data.size () != 22 + 8ULL * count)
    throw std::invalid_argument ("invalid DNG illuminant spectrum");
  const auto start = value (6), step = value (14);
  if (start <= 0 || step <= 0)
    throw std::invalid_argument ("invalid DNG illuminant wavelengths");
  std::vector<double> samples (count);
  for (std::size_t i = 0; i < count; ++i)
    samples[i] = value (22 + 8 * i);

  static constexpr std::array<std::array<double, 3>, 471> observer{ {
#include "external/cie_xyz_1931_2deg.inc"
  } };
  std::array<double, 3> xyz{};
  for (std::size_t i = 0; i < observer.size (); ++i)
    {
      const auto wavelength = 360. + double (i);
      const auto position
          = std::clamp ((wavelength - start) / step, 0., double (count - 1));
      const auto lo = std::min (std::size_t (position), count - 2);
      const auto power
          = std::lerp (samples[lo], samples[lo + 1], position - lo);
      for (std::size_t k = 0; k < 3; ++k)
        xyz[k] += power * observer[i][k];
    }
  const auto sum = xyz[0] + xyz[1] + xyz[2];
  if (!(sum > 0))
    throw std::invalid_argument ("empty DNG illuminant spectrum");
  return { xyz[0] / sum, xyz[1] / sum };
}

struct lamp
{
  double temperature;
  std::array<double, 2> xy;
};

// EXIF light sources in common/exif.cc:237-263
lamp
_illuminant (const directory &tags, std::size_t index)
{
  const auto *tag = tags.find (illuminants[index]);
  if (!tag)
    return {};
  if (tag->typeId () != Exiv2::unsignedShort || tag->count () != 1)
    throw std::invalid_argument ("invalid DNG calibration illuminant");
  switch (tag->toInt64 ())
    {
    case 1:
    case 4:
    case 9:
    case 20:
      return { 5500, { .3324, .3474 } };
    case 2:
      return { 4230, { .37208, .37529 } };
    case 3:
    case 17:
      return { 2850, { .4476, .4074 } };
    case 10:
    case 21:
      return { d65_temperature, { .3127, .3290 } };
    case 11:
    case 22:
      return { 7500, { .2990, .3149 } };
    case 12:
      return { 6430, { .31310, .33727 } };
    case 13:
      return { 5000, { .34588, .35875 } };
    case 14:
      return { 4150, { .37417, .37281 } };
    case 15:
      return { 3450, { .40910, .39430 } };
    case 16:
      return { 2940, { .44018, .40329 } };
    case 18:
      return { 4871, { .348483, .351747 } };
    case 19:
      return { 6774, { .310061, .316150 } };
    case 23:
      return { 5000, { .3457, .3585 } };
    case 24:
      return { 3200, { .40910, .39430 } };
    case 255:
      {
        const auto xy = _custom_light (tags, index);
        return { dng_temperature (xy[0], xy[1]), xy };
      }
    default:
      return {};
    }
}

// DNG 1.7.1 pp. 94-95. the last field is a hint, never a clip level
bool
_hdr (const directory &tags)
{
  if (!tags.find (dynamic_range))
    return false;
  const auto bytes = tags.data (dynamic_range);
  if (bytes.size () != 8 || Exiv2::getUShort (bytes.data (), tags.order) != 1)
    throw std::invalid_argument ("unsupported DNG profile range");
  const auto range = Exiv2::getUShort (bytes.data () + 2, tags.order);
  const auto hint = Exiv2::getFloat (bytes.data () + 4, tags.order);
  if (range > 1 || !std::isfinite (hint) || (!range && hint > 1))
    throw std::invalid_argument ("invalid DNG profile range");
  return range == 1;
}

void
_read_maps (const directory &tags, dng_profile &profile)
{
  const auto *size = tags.find (map_dimensions);
  if (!size || (size->count () != 2 && size->count () != 3))
    return;
  const auto hues = size->toInt64 (0), saturations = size->toInt64 (1),
             values = size->count () == 3 ? size->toInt64 (2) : 1;
  constexpr int most = 1 << 24;
  if (hues < 1 || saturations < 2 || values < 1 || hues > most
      || saturations > most / hues || values > most / hues / saturations)
    return;
  for (auto &light : profile.lights)
    {
      auto map = tags.numbers (hue_sat_maps[light.index],
                               std::size_t (3 * hues * saturations * values));
      bool usable = true;
      // hue shifts, and factors that keep any light in the range of a float
      for (std::size_t i = 0; i < map.size (); ++i)
        usable &= i % 3 == 0 || (map[i] >= 0 && map[i] <= 1000);
      if (usable)
        light.map = std::move (map);
    }
  profile.hues = int (hues);
  profile.saturations = int (saturations);
  profile.values = int (values);
  // DNG 1.7.1 p. 64: the encoding applies only to 3D maps
  profile.encoded = values > 1 && tags.integer (map_encoding) == 1;
}

// as the DNG SDK does before it mixes the matrices of two lights
matrix
_normalized_color (matrix m)
{
  float most = 0;
  for (int i = 0; i < 3; ++i)
    most = std::max (most,
                     .9642f * m[3 * i] + m[3 * i + 1] + .8249f * m[3 * i + 2]);
  for (auto &v : m)
    v /= most > 0 ? most : 1;
  return m;
}

std::optional<matrix>
_normalized_forward (std::optional<matrix> m)
{
  constexpr float white[]{ .9642f, 1, .8249f };
  for (int i = 0; m && i < 3; ++i)
    {
      const float sum = (*m)[3 * i] + (*m)[3 * i + 1] + (*m)[3 * i + 2];
      if (!(std::abs (sum) > 1e-6f))
        return {};
      for (int j = 0; j < 3; ++j)
        (*m)[3 * i + j] *= white[i] / sum;
    }
  return m;
}

// color matrices as they are in the file
dng_profile
_read (const directory &tags)
{
  dng_profile profile;
  std::array<lamp, 3> lamps{};
  for (std::size_t i = 0; i < lamps.size (); ++i)
    {
      lamps[i] = _illuminant (tags, i);
      if (const auto color = tags.invertible (color_matrices[i]))
        profile.lights.push_back (
            { i, lamps[i].temperature, *color,
              _normalized_forward (tags.invertible (forward_matrices[i])) });
      else if (tags.integer (illuminants[i]) == 255)
        throw std::invalid_argument ("missing DNG custom calibration matrix");
    }
  // a matrix of an unknown light helps only if there is no other
  if (std::ranges::any_of (profile.lights, [] (const auto &light)
                             { return light.temperature > 0; }))
    std::erase_if (profile.lights,
                   [] (const auto &light) { return !light.temperature; });
  else if (!profile.lights.empty ())
    {
      profile.lights.resize (1);
      profile.lights.front ().temperature = d65_temperature;
    }
  profile.hdr = _hdr (tags);
  _read_maps (tags, profile);
  if (tags.find (illuminants[2]))
    {
      // DNG 1.7.1 p. 101 requires a complete triple with distinct whites
      if (profile.lights.size () != 3)
        throw std::invalid_argument ("incomplete DNG calibration");
      for (std::size_t i = 0; i < 3; ++i)
        {
          const auto &a = profile.lights[i], &b = profile.lights[(i + 1) % 3];
          if (lamps[a.index].xy == lamps[b.index].xy
              || 1 / a.temperature == 1 / b.temperature)
            throw std::invalid_argument ("indistinguishable DNG illuminants");
          if (bool (a.forward) != bool (b.forward)
              || a.map.empty () != b.map.empty ())
            throw std::invalid_argument ("incomplete DNG calibration");
        }
    }
  profile.name = tags.text (profile_name);
  profile.signature = tags.text (profile_signature);
  return profile;
}

std::optional<noise_profile>
_noise (const Exiv2::ExifData &tags)
{
  auto tag = tags.findKey (Exiv2::ExifKey ("Exif.SubImage1.NoiseProfile"));
  if (tag == tags.end ())
    tag = tags.findKey (Exiv2::ExifKey ("Exif.Image.NoiseProfile"));
  if (tag == tags.end () || (tag->count () != 2 && tag->count () != 6))
    return {};

  noise_profile result;
  bool generic = true;
  for (int c = 0; c < 3; ++c)
    {
      const int i = tag->count () == 2 ? 0 : 2 * c;
      const float a = tag->toFloat (i), b = tag->toFloat (i + 1);
      if (!(a > 0 && std::isfinite (a) && std::isfinite (b)))
        return {};
      if (std::abs (a - result.a[c]) > 1e-6f || std::abs (b) > 1e-7f)
        generic = false;
      result.a[c] = a;
      result.b[c] = b;
    }
  // some cameras repeat the generic poissonian model (common/exif.cc:1133)
  return generic ? std::nullopt : std::optional (result);
}

void
_normalize (dng_profile &profile)
{
  for (auto &light : profile.lights)
    light.color = _normalized_color (light.color);
}
}

void
read_calibration (input_facts &facts, const Exiv2::Image &file)
{
  const directory tags{ file.exifData (), file.byteOrder () };
  facts.dng_noise = _noise (tags.tags);
  auto profile = _read (tags);
  if (profile.lights.empty ())
    return;
  auto camera = std::make_shared<dng_camera> ();
  // RawSpeed's DngDecoder::parseColorMatrix uses the first D65 tag
  // without applying the individual calibration or analog balance
  for (const auto &light : profile.lights)
    if (light.index < 2 && tags.integer (illuminants[light.index]) == 21)
      {
        camera->standard = light.color;
        break;
      }
  if (!camera->standard && facts.backend == raw_backend::libraw)
    camera->standard = facts.xyz_to_camera;
  if (const auto balance = tags.numbers (analog_balance, 3);
      !balance.empty () && std::ranges::min (balance) > 0)
    std::ranges::copy (balance, camera->balance.begin ());
  for (std::size_t i = 0; i < 3; ++i)
    camera->calibration[i] = tags.invertible (camera_calibrations[i]);
  camera->signature = tags.text (camera_signature);

  const auto &nearest = *std::ranges::min_element (
      profile.lights, {}, [] (const auto &light)
        { return std::abs (light.temperature - d65_temperature); });
  auto &color = facts.xyz_to_camera.emplace (nearest.color);
  if (const auto &own = camera->calibration[nearest.index];
      own && camera->signature == profile.signature)
    for (int i = 0; i < 9; ++i)
      {
        color[i] = 0;
        for (int j = 0; j < 3; ++j)
          color[i] += (*own)[i / 3 * 3 + j] * nearest.color[3 * j + i % 3];
      }
  for (int i = 0; i < 9; ++i)
    color[i] *= camera->balance[i / 3];

  // AsShotWhiteXY replaces AsShotNeutral (DNG 1.7.1, p. 36). The default
  // matrix and a selected DNG profile can see different camera neutrals
  if (const auto xy = tags.numbers (50729, 2);
      !xy.empty () && xy[0] > 0 && xy[1] > 0 && xy[0] + xy[1] < 1)
    {
      const auto x = xy[0], y = xy[1];
      std::array<float, 3> neutral;
      for (int i = 0; i < 3; ++i)
        neutral[i] = (color[3 * i] * x + color[3 * i + 1] * y
                      + color[3 * i + 2] * (1 - x - y))
                     / y;
      if (std::ranges::all_of (neutral, [] (float v)
                                 { return v > 0 && std::isfinite (v); }))
        {
          camera->white_xy = { x, y };
          facts.as_shot_neutral = neutral;
        }
    }

  if (profile.lights.size () > 1
      || std::ranges::any_of (
          profile.lights, [] (const auto &light)
            { return light.forward || !light.map.empty (); }))
    {
      _normalize (profile);
      camera->profile = std::move (profile);
    }
  facts.dng = std::move (camera);
}

bool
is_dcp (std::span<const std::uint8_t> bytes)
{
  return bytes.size () > 8
         && (!std::memcmp (bytes.data (), "IIRC", 4)
             || !std::memcmp (bytes.data (), "MMCR", 4));
}

dng_profile
read_dcp (std::span<const std::uint8_t> bytes)
{
  if (!is_dcp (bytes) || bytes.size () > 1u << 28)
    throw std::invalid_argument ("not a DNG camera profile");
  std::vector<std::uint8_t> tiff (bytes.begin (), bytes.end ());
  const bool little = tiff[0] == 'I';
  tiff[2] = little ? 42 : 0;
  tiff[3] = little ? 0 : 42;
  Exiv2::ExifData data;
  try
    {
      Exiv2::ExifParser::decode (data, tiff.data (), tiff.size ());
    }
  catch (const Exiv2::Error &error)
    {
      throw std::invalid_argument (error.what ());
    }
  auto profile
      = _read ({ data, little ? Exiv2::littleEndian : Exiv2::bigEndian });
  if (profile.lights.empty ())
    throw std::invalid_argument ("the DNG camera profile has no color matrix");
  _normalize (profile);
  return profile;
}
}
