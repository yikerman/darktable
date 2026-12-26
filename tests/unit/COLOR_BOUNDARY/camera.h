/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/RAW_LAYOUT/fixtures.h"

#include <cmath>
#include <optional>
#include <string>
#include <vector>

// a camera with a DNG profile, and what the specification makes of it. all of
// the arithmetic is independent of the application
namespace dt::cases
{
using triple = std::array<double, 3>;
using matrix = std::array<double, 9>; // rows

inline triple
times (const matrix &m, const triple &v)
{
  triple out{};
  for (int i = 0; i < 9; ++i)
    out[i / 3] += m[i] * v[i % 3];
  return out;
}

inline matrix
times (const matrix &a, const matrix &b)
{
  matrix out{};
  for (int i = 0; i < 27; ++i)
    out[i / 9 * 3 + i % 3]
        += a[i / 9 * 3 + i / 3 % 3] * b[i / 3 % 3 * 3 + i % 3];
  return out;
}

inline matrix
inverted (const matrix &m)
{
  matrix out;
  double det = 0;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      {
        const auto at = [&] (int r, int c) { return m[(r % 3) * 3 + c % 3]; };
        out[3 * j + i] = at (i + 1, j + 1) * at (i + 2, j + 2)
                         - at (i + 1, j + 2) * at (i + 2, j + 1);
      }
  for (int j = 0; j < 3; ++j)
    det += m[j] * out[3 * j];
  for (auto &v : out)
    v /= det;
  return out;
}

inline matrix
scaling (const triple &v)
{
  return { v[0], 0, 0, 0, v[1], 0, 0, 0, v[2] };
}

// CIE 1931, relative to Y=1
inline triple
light (double x, double y)
{
  return { x / y, 1, (1 - x - y) / y };
}
// a lamp of 2700 K, for which the calibration for A holds alone
inline const triple lamp = light (.4599, .4106), d65 = light (.31271, .32902),
                    d50{ .9642, 1, .8249 };

struct hue_sat
{
  int hues, saturations, values;
  bool encoded;
  std::vector<float> entries;
};

struct dng_tags
{
  // in the light of a lamp, this sensor sees more red than green
  matrix color_a{ 1.3776, -.4556, -.0894, -.4129, 1.2215,
                  .2135,  -.0668, .1693,  .6518 },
      color_d65{ .8139, -.2171, -.0664, -.8747, 1.6541,
                 .2295, -.1295, .2008,  .8093 };
  // rows add up to D50
  std::optional<matrix> forward_a{ { .6227, .3389, .0026, .2548, .9378, -.1926,
                                     .0156, -.1330, .9423 } },
      forward_d65{ { .6377, .2769, .0496, .2057, .9500, -.1557, .0246, -.1500,
                     .9503 } };
  matrix calibration_a{ 1.02, 0, 0, 0, 1, 0, 0, 0, .97 },
      calibration_d65{ .99, 0, 0, 0, 1, 0, 0, 0, 1.03 };
  triple balance{ 1, 1, 1.05 };
  std::optional<std::array<float, 2>> white_xy{};
  std::optional<hue_sat> map{};    // of both
  std::string signature = "maker"; // of the profile. the camera's is "maker"
};

// the specification's rendering for one light that a calibration illuminant
// has, so that nothing is mixed
struct dng_model
{
  matrix color, individual;
  std::optional<matrix> forward;
  triple white; // XYZ of the light

  // what the sensor gives for a color
  triple
  seen (const triple &xyz) const
  {
    return times (individual, times (color, xyz));
  }

  // from the sensor to XYZ D50 with the light as white
  matrix
  to_pcs () const
  {
    const auto neutral = seen (white);
    if (forward)
      {
        const auto model = inverted (individual);
        const auto reference = times (model, neutral);
        return times (*forward,
                      times (scaling ({ 1 / reference[0], 1 / reference[1],
                                        1 / reference[2] }),
                             model));
      }
    // linear Bradford
    constexpr matrix cones{ .8951, .2664, -.1614, -.7502, 1.7135,
                            .0367, .0389, -.0685, 1.0296 };
    const auto from = times (cones, white), to = times (cones, d50);
    return times (times (inverted (cones),
                         times (scaling ({ to[0] / from[0], to[1] / from[1],
                                           to[2] / from[2] }),
                                cones)),
                  inverted (times (individual, color)));
  }
};

inline dng_model
model_of (const dng_tags &t, bool daylight, bool own_calibration = true)
{
  const matrix same{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  return { daylight ? t.color_d65 : t.color_a,
           times (scaling (t.balance), !own_calibration ? same
                                       : daylight       ? t.calibration_d65
                                                        : t.calibration_a),
           daylight ? t.forward_d65 : t.forward_a, daylight ? d65 : lamp };
}

// common/colorspaces.h and iop/colorin.c:220-324 of the C code, for colors
// that the map does not clip
inline triple
hue_sat_mapped (const hue_sat &map, const triple &rgb)
{
  const double high = std::ranges::max (rgb), low = std::ranges::min (rgb);
  const double delta = high - low;
  double h = 0;
  if (delta > 0)
    {
      h = high == rgb[0]   ? (rgb[1] - rgb[2]) / delta
          : high == rgb[1] ? 2 + (rgb[2] - rgb[0]) / delta
                           : 4 + (rgb[0] - rgb[1]) / delta;
      h /= 6;
      h -= std::floor (h);
    }
  const auto encode = [] (double x)
    {
      return x <= .0031308 ? 12.92 * x : 1.055 * std::pow (x, 1 / 2.4) - .055;
    };
  const auto decode = [] (double x)
    { return x <= .04045 ? x / 12.92 : std::pow ((x + .055) / 1.055, 2.4); };
  double s = high > 0 ? delta / high : 0;
  // DNG 1.7.1 p. 64 limits the encoding to three-dimensional maps
  const bool srgb = map.values > 1 && map.encoded;
  double v = srgb ? encode (high) : high;
  const double at[]{ s * (map.saturations - 1), h * map.hues,
                     v * (map.values - 1) };
  triple fix{};
  for (int corner = 0; corner < 8; ++corner)
    {
      const int size[]{ map.saturations, map.hues, map.values };
      int index[3];
      double weight = 1;
      for (int i = 0; i < 3; ++i)
        {
          const int base = std::min (int (at[i]), size[i] - 1);
          const bool next = corner >> i & 1;
          weight *= next ? at[i] - base : 1 - (at[i] - base);
          index[i] = i == 1 ? (base + next) % size[i]
                            : std::min (base + next, size[i] - 1);
        }
      for (int k = 0; k < 3; ++k)
        fix[k] += weight
                  * map.entries[3
                                    * ((index[2] * map.hues + index[1])
                                           * map.saturations
                                       + index[0])
                                + k];
    }
  h += fix[0] / 360;
  h = 6 * (h - std::floor (h));
  s = std::min (s * fix[1], 1.);
  v *= fix[2];
  if (srgb)
    v = decode (v);
  const int sector = int (h) % 6;
  const double f = h - int (h), p = v * (1 - s), q = v * (1 - s * f),
               t = v * (1 - s * (1 - f));
  const triple sectors[]{ { v, t, p }, { q, v, p }, { p, v, t },
                          { p, q, v }, { t, p, v }, { v, p, q } };
  return sectors[sector];
}

// tags that this libtiff may not know
inline void
write_dng_profile (TIFF *t, const dng_tags &tags, const triple &neutral)
{
  const auto field
      = [] (std::uint32_t tag, TIFFDataType type, const char *name)
    {
      return TIFFFieldInfo{
        tag, TIFF_VARIABLE2,     TIFF_VARIABLE2,           type, FIELD_CUSTOM,
        1,   type != TIFF_ASCII, const_cast<char *> (name)
      };
    };
  static const TIFFFieldInfo fields[]{
    field (50723, TIFF_SRATIONAL, "CameraCalibration1"),
    field (50724, TIFF_SRATIONAL, "CameraCalibration2"),
    field (50727, TIFF_RATIONAL, "AnalogBalance"),
    field (50964, TIFF_SRATIONAL, "ForwardMatrix1"),
    field (50965, TIFF_SRATIONAL, "ForwardMatrix2"),
    field (50937, TIFF_LONG, "ProfileHueSatMapDims"),
    field (50938, TIFF_FLOAT, "ProfileHueSatMapData1"),
    field (50939, TIFF_FLOAT, "ProfileHueSatMapData2"),
    field (51107, TIFF_LONG, "ProfileHueSatMapEncoding"),
    { 50931, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 0,
      const_cast<char *> ("CameraCalibrationSignature") },
    { 50932, -1, -1, TIFF_ASCII, FIELD_CUSTOM, 1, 0,
      const_cast<char *> ("ProfileCalibrationSignature") }
  };
  TIFFMergeFieldInfo (t, fields, std::size (fields));
  const auto floats = [&] (std::uint32_t tag, const auto &values)
    {
      const std::vector<float> narrow (values.begin (), values.end ());
      if (!TIFFSetField (t, tag, std::uint32_t (narrow.size ()),
                         narrow.data ()))
        throw std::runtime_error ("cannot write a DNG tag");
    };
  const auto short_floats = [&] (std::uint32_t tag, const auto &values)
    {
      const std::vector<float> narrow (values.begin (), values.end ());
      TIFFSetField (t, tag, int (narrow.size ()), narrow.data ());
    };
  if (tags.white_xy)
    {
      TIFFUnsetField (t, TIFFTAG_ASSHOTNEUTRAL);
      if (!TIFFSetField (t, TIFFTAG_ASSHOTWHITEXY, tags.white_xy->data ()))
        throw std::runtime_error ("cannot write the white point");
    }
  else
    short_floats (TIFFTAG_ASSHOTNEUTRAL, neutral);
  short_floats (TIFFTAG_COLORMATRIX1, tags.color_a);
  short_floats (TIFFTAG_COLORMATRIX2, tags.color_d65);
  TIFFSetField (t, TIFFTAG_CALIBRATIONILLUMINANT1, 17);
  TIFFSetField (t, TIFFTAG_CALIBRATIONILLUMINANT2, 21);
  floats (50723, tags.calibration_a);
  floats (50724, tags.calibration_d65);
  floats (50727, tags.balance);
  if (tags.forward_a)
    floats (50964, *tags.forward_a);
  if (tags.forward_d65)
    floats (50965, *tags.forward_d65);
  TIFFSetField (t, 50931, "maker");
  TIFFSetField (t, 50932, tags.signature.c_str ());
  if (const auto &map = tags.map)
    {
      const std::uint32_t size[]{ std::uint32_t (map->hues),
                                  std::uint32_t (map->saturations),
                                  std::uint32_t (map->values) },
          encoding[]{ map->encoded };
      TIFFSetField (t, 50937, 3u, size);
      TIFFSetField (t, 51107, 1u, encoding);
      floats (50938, map->entries);
      floats (50939, map->entries);
    }
}

struct calibration_tags
{
  std::array<unsigned, 3> light{ 17, 21, 0 };
  std::array<std::vector<std::uint8_t>, 3> data{};
  std::optional<hue_sat> third{};
  std::vector<std::uint8_t> range{};
};

// the same as a file of its own
inline std::vector<std::uint8_t>
dcp_file (const dng_tags &tags, bool little = true,
          const calibration_tags &extra = {})
{
  const std::uint8_t order = little ? 'I' : 'M';
  std::vector<std::uint8_t> file{ order, order };
  const auto put
      = [&] (std::vector<std::uint8_t> &out, std::uint32_t value, int bytes)
    {
      for (int i = 0; i < bytes; ++i)
        out.push_back (
            std::uint8_t (value >> 8 * (little ? i : bytes - 1 - i)));
    };
  put (file, 0x4352, 2);
  put (file, 8, 4);
  struct entry
  {
    std::uint16_t tag, type;
    std::uint32_t count;
    std::vector<std::uint8_t> data;
  };
  std::vector<entry> entries;
  const auto floats = [&] (std::uint16_t tag, const auto &values)
    {
      auto &e = entries.emplace_back (tag, 11, std::uint32_t (values.size ()));
      for (const double v : values)
        put (e.data, std::bit_cast<std::uint32_t> (float (v)), 4);
    };
  const auto rationals = [&] (std::uint16_t tag, const auto &values)
    {
      auto &e = entries.emplace_back (tag, 10, std::uint32_t (values.size ()));
      for (const double v : values)
        {
          put (e.data, std::uint32_t (std::lround (v * 10000)), 4);
          put (e.data, 10000, 4);
        }
    };
  const auto text = [&] (std::uint16_t tag, const std::string &s)
    {
      auto &e = entries.emplace_back (tag, 2, std::uint32_t (s.size () + 1));
      e.data.assign (s.begin (), s.end ());
      e.data.push_back (0);
    };
  const auto shorts = [&] (std::uint16_t tag, std::uint32_t v)
    { put (entries.emplace_back (tag, 3, 1u).data, v, 2); };
  const auto longs
      = [&] (std::uint16_t tag, std::initializer_list<std::uint32_t> values)
    {
      auto &e = entries.emplace_back (tag, 4, std::uint32_t (values.size ()));
      for (const auto v : values)
        put (e.data, v, 4);
    };
  // in ascending order
  rationals (50721, tags.color_a);
  rationals (50722, tags.color_d65);
  shorts (50778, extra.light[0]);
  shorts (50779, extra.light[1]);
  text (50932, tags.signature);
  text (50936, "a look");
  if (const auto &map = tags.map)
    {
      longs (50937,
             { std::uint32_t (map->hues), std::uint32_t (map->saturations),
               std::uint32_t (map->values) });
      floats (50938, map->entries);
      floats (50939, map->entries);
    }
  if (tags.forward_a)
    rationals (50964, *tags.forward_a);
  if (tags.forward_d65)
    rationals (50965, *tags.forward_d65);
  if (tags.map)
    longs (51107, { tags.map->encoded });

  if (extra.light[2])
    {
      shorts (52529, extra.light[2]);
      rationals (52531, tags.color_a);
    }
  const auto block
      = [&] (std::uint16_t tag, const std::vector<std::uint8_t> &bytes)
    {
      if (!bytes.empty ())
        entries.push_back ({ tag, 7, std::uint32_t (bytes.size ()), bytes });
    };
  for (std::size_t i = 0; i < extra.data.size (); ++i)
    block (52533 + i, extra.data[i]);
  if (extra.third)
    floats (52537, extra.third->entries);
  block (52551, extra.range);
  put (file, std::uint32_t (entries.size ()), 2);
  auto offset = std::uint32_t (file.size () + 12 * entries.size () + 4);
  std::vector<std::uint8_t> values;
  for (auto &e : entries)
    {
      put (file, e.tag, 2);
      put (file, e.type, 2);
      put (file, e.count, 4);
      if (e.data.size () <= 4)
        {
          e.data.resize (4);
          file.insert (file.end (), e.data.begin (), e.data.end ());
          continue;
        }
      put (file, offset + std::uint32_t (values.size ()), 4);
      values.insert (values.end (), e.data.begin (), e.data.end ());
      if (values.size () % 2)
        values.push_back (0);
    }
  put (file, 0, 4);
  file.insert (file.end (), values.begin (), values.end ());
  return file;
}
}
