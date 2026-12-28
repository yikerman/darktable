/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/generate.hpp"

#include <bit>
#include <format>
#include <numbers>

namespace dt::laws
{
std::uint32_t
dice::next ()
{
  if (!seeded)
    {
      std::uint32_t value = 0;
      const auto n = std::min<std::size_t> (4, bytes.size ());
      for (std::size_t i = 0; i < n; ++i)
        value |= std::uint32_t (bytes[i]) << (24 - 8 * i);
      bytes = bytes.subspan (n);
      return value;
    }
  // splitmix64, the same on every platform
  auto z = state += 0x9e3779b97f4a7c15;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
  z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
  return std::uint32_t ((z ^ (z >> 31)) >> 32);
}

float
dice::number (double low, double high)
{
  if (wild && one_in (16))
    return std::bit_cast<float> (next ());
  switch (below (8))
    {
    case 6:
      return float (low);
    case 7:
      return float (high);
    default:
      return float (between (low, high));
    }
}

static mask_point
_point (dice &d)
{
  return { d.number (-.2, 1.2), d.number (-.2, 1.2) };
}

drawn_shape
any_shape (dice &d)
{
  constexpr double pi = std::numbers::pi;
  switch (d.below (3))
    {
    case 0:
      return ellipse{ _point (d),         d.number (.01, .6),
                      d.number (.01, .6), d.number (-pi, pi),
                      d.number (0, .3),   d.one_in (2) };
    case 1:
      return gradient{ _point (d), d.number (-pi, pi), d.number (.001, .8),
                       d.number (-2, 2), d.one_in (2) };
    default:
      {
        stroke s{ {}, d.one_in (2) };
        const int n = d.wild ? d.below (6) : d.from (s.closed ? 3 : 1, 6);
        for (int i = 0; i < n; ++i)
          {
            mask_knot k{ _point (d), d.number (.005, .2), d.number (0, 1),
                         d.number (0, 1) };
            if (d.one_in (3))
              k.in = _point (d);
            if (d.one_in (3))
              k.out = _point (d);
            s.knots.push_back (k);
          }
        return s;
      }
    }
}

mask
any_mask (dice &d, instance_id producer, std::span<const mask_id> others)
{
  mask m{ producer, 0.f };
  const auto side = [&] { return d.upto (guide::candidate); };
  switch (d.below (others.empty () ? 4 : 5))
    {
    case 0:
      m.value = d.number (0, 1);
      break;
    case 1:
      m.value
          = threshold{ side (), d.upto (channel::blue), d.number (-.5, 1.5) };
      break;
    case 2:
      {
        parametric range{};
        range.component = d.upto (mask_channel::lab_hue);
        for (auto &band : range.bands)
          {
            band.enabled = d.one_in (2);
            band.invert = d.one_in (2);
            for (auto &limit : band.limits)
              limit = d.number (-.1, 1.1);
            if (!d.wild)
              std::ranges::sort (band.limits);
          }
        m.value = range;
        break;
      }
    case 3:
      std::visit ([&] (const auto &shape) { m.value = shape; }, any_shape (d));
      break;
    default:
      {
        mask_group group;
        group.combine
            = dt_masks_combine_t (d.from (1, DT_MASKS_COMBINE_SCREEN));
        for (int n = d.from (0, 4); n; --n)
          group.members.push_back ({ others[d.below (int (others.size ()))],
                                     d.upto (DT_MASKS_COMBINE_SCREEN),
                                     !d.one_in (5), d.number (0, 1),
                                     d.one_in (3) });
        m.value = std::move (group);
      }
    }
  m.opacity = d.one_in (2) ? d.number (0, 1) : 1;
  m.invert = d.one_in (3);
  m.enabled = !d.one_in (8);
  if (d.one_in (3))
    m.refine = { side (),
                 d.one_in (2) ? d.number (0, 8) : 0,
                 d.one_in (4) ? d.number (0, 8) : 0,
                 d.number (-1, 1),
                 d.number (-1, 1),
                 d.one_in (3) ? d.number (-1, 1) : 0,
                 d.one_in (2) };
  return m;
}

static std::string
_text (dice &d)
{
  std::string text;
  for (int n = d.below (12); n; --n)
    text += char (d.from (d.wild ? 0 : 32, 126));
  return text;
}

static field_value
_value (dice &d, const field_spec &spec, bool moderate)
{
  if (std::holds_alternative<float> (spec.initial))
    {
      // the hard range can be that of the type
      const bool soft = moderate || !d.one_in (3);
      const float low = float (spec.min), high = float (spec.max);
      const float value
          = std::clamp (d.number (soft ? spec.soft_min : spec.min,
                                  soft ? spec.soft_max : spec.max),
                        low, high);
      if (!moderate)
        return value;
      const auto u = d.between (0, 1);
      const float initial = std::get<float> (spec.initial);
      return std::clamp (float (initial + u * u * (value - initial)), low,
                         high);
    }
  if (std::holds_alternative<std::int32_t> (spec.initial))
    {
      const auto low = std::int64_t (std::ceil (spec.min)),
                 high = std::int64_t (std::floor (spec.max));
      return std::int32_t (low
                           + std::int64_t (std::uint64_t (d.next ())
                                               * std::uint64_t (high - low + 1)
                                           >> 32));
    }
  if (std::holds_alternative<bool> (spec.initial))
    return d.one_in (2);
  if (std::holds_alternative<std::string> (spec.initial))
    return _text (d);
  if (const auto *a = std::get_if<std::vector<float>> (&spec.initial))
    {
      // no field says which lengths and values fit, so try some near the
      // initial ones
      auto values = *a;
      if (values.empty () || d.one_in (3))
        {
          const auto filled = d.number (.1, 1);
          values.resize (d.below (33), filled);
        }
      for (auto &v : values)
        if (d.one_in (4))
          {
            v *= d.number (.5, 1.5);
            v += d.number (-1, 1);
          }
      return values;
    }
  if (std::holds_alternative<drawn_shape> (spec.initial))
    return any_shape (d);
  if (std::holds_alternative<std::vector<operation_record>> (spec.initial))
    {
      std::vector<operation_record> entries;
      for (int n = d.below (4); n; --n)
        {
          auto &entry = entries.emplace_back ();
          for (const auto &part : spec.record)
            entry.fields.emplace (part.key, d.one_in (4)
                                                ? part.initial
                                                : _value (d, part, moderate));
        }
      return entries;
    }
  // a layer and an asset name something beside the settings
  return spec.initial;
}

static void
_vary (dice &d, const parameter_spec &spec, operation_fields &fields,
       bool moderate, const auto &accept)
{
  for (const auto &field : spec.fields)
    {
      if (d.one_in (4))
        continue;
      auto &value = fields.at (field.key);
      const auto before = value;
      for (int tries = 0; tries < 8; ++tries)
        {
          value = _value (d, field, moderate);
          if (accept (fields))
            break;
          value = before;
        }
    }
}

operation_values
any_settings (dice &d, const operation_spec &spec, const input_facts &facts,
              bool moderate)
{
  const auto accept = [&] (const operation_fields &fields)
    {
      const auto settings = spec.parse (fields);
      return settings
             && !(spec.lacks && spec.lacks (*settings, facts.traits ()));
    };
  operation_values result = defaults (spec.name);
  if (const auto initial = spec.initial ? spec.initial (facts) : std::nullopt)
    result.fields = spec.write (initial->params);
  if (!spec.presets.empty () && d.one_in (4))
    result.fields = spec.presets[d.below (int (spec.presets.size ()))].fields;
  else if (!d.one_in (8))
    _vary (d, spec, result.fields, moderate, accept);
  return result;
}

static void
_other_digits (dice &d, operation_fields &fields)
{
  const auto change = [&] (float &v) { v *= 1 + d.among ({ -1e-6f, 1e-6f }); };
  for (auto &[key, value] : fields)
    if (auto *number = std::get_if<float> (&value))
      change (*number);
    else if (auto *numbers = std::get_if<std::vector<float>> (&value))
      std::ranges::for_each (*numbers, change);
    else if (auto *records
             = std::get_if<std::vector<operation_record>> (&value))
      for (auto &entry : *records)
        _other_digits (d, entry.fields);
}

operation_values
other_digits (dice &d, const operation_values &values)
{
  auto result = values;
  for (auto &[key, value] : result.fields)
    {
      // a number at the end of its range stays
      operation_fields one{ { key, value } };
      _other_digits (d, one);
      std::swap (value, one.at (key));
      if (!bind_operation (result))
        std::swap (value, one.at (key));
    }
  return result;
}

operation_fields
any_fields (dice &d, const parameter_spec &spec)
{
  auto fields = defaults (spec.fields);
  _vary (d, spec, fields, true, [&] (const operation_fields &changed)
           { return spec.parse (changed).has_value (); });
  return fields;
}

// two lights, of which one can lack what the other has
static std::shared_ptr<const dng_camera>
_any_dng (dice &d, const std::array<float, 9> &color)
{
  auto camera = std::make_shared<dng_camera> ();
  for (auto &v : camera->balance)
    v = float (d.between (.9, 1.1));
  auto &profile = camera->profile.emplace ();
  profile.hues = d.from (1, 6);
  profile.saturations = d.from (2, 4);
  profile.values = d.among ({ 1, 3 });
  profile.encoded = d.one_in (2);
  const auto entries = profile.hues * profile.saturations * profile.values;
  for (std::size_t i = 0; i < 2; ++i)
    {
      dng_profile::light light{ i, i ? 6500. : 2850., color };
      if (d.one_in (2))
        // the primaries of ProPhoto RGB
        light.forward
            = { .7977f, .1352f, .0313f, .2880f, .7119f, .0001f, 0, 0, .8249f };
      if (d.one_in (2))
        for (int n = 0; n < entries; ++n)
          light.map.insert (
              light.map.end (),
              { d.number (-30, 30), d.number (.5, 1.5), d.number (.5, 1.5) });
      profile.lights.push_back (std::move (light));
    }
  return camera;
}

input_facts
any_facts (dice &d, input_kind kind, int width, int height)
{
  input_facts f{};
  f.decoder = kind == input_kind::rgb          ? image_decoder::tiff
              : kind == input_kind::xtrans     ? image_decoder::xtrans
              : kind == input_kind::monochrome ? image_decoder::monochrome
                                               : image_decoder::bayer;
  f.working = kind == input_kind::rgb ? DT_COLORSPACE_LIN_REC709
                                      : DT_COLORSPACE_NONE;
  f.full = f.active = { 0, 0, width, height };
  f.exif_orientation = d.from (1, 8);
  f.baseline_exposure = d.number (-1, 1);
  f.camera_bias = d.number (-2, 2);
  if (kind == input_kind::rgb)
    return f;

  // the sensor has a margin, and its pattern starts anywhere
  f.active.x = d.below (7);
  f.active.y = d.below (7);
  f.full.width += f.active.x + d.below (7);
  f.full.height += f.active.y + d.below (7);
  f.iso = d.among ({ 0.f, 100.f, 1600.f, 12800.f });
  f.white = d.among ({ 1023.f, 4095.f, 16383.f, 65535.f });
  for (auto &b : f.black)
    b = d.number (0, f.white / 8);
  if (kind == input_kind::monochrome)
    return f;

  static constexpr std::array<std::uint8_t, 4> patterns[]{
    { 0, 1, 1, 2 }, { 1, 0, 2, 1 }, { 1, 2, 0, 1 }, { 2, 1, 1, 0 }
  };
  f.cfa = { patterns[d.below (4)] };
  if (kind == input_kind::xtrans)
    {
      static constexpr std::string_view sites = "GBGGRG"
                                                "RGRBGB"
                                                "GBGGRG"
                                                "GRGGBG"
                                                "BGBRGR"
                                                "GRGGBG";
      const int dx = d.below (6), dy = d.below (6);
      auto &pattern = f.xtrans.emplace ();
      for (int i = 0; i < 36; ++i)
        {
          const char color = sites[(i / 6 + dy) % 6 * 6 + (i + dx) % 6];
          pattern[i] = color == 'R' ? 0 : color == 'G' ? 1 : 2;
        }
    }
  // near that of a real camera, so that no light has a negative response
  static constexpr std::array<float, 9> matrix{ .8139f,  -.2171f, -.0664f,
                                                -.8747f, 1.6541f, .2295f,
                                                -.1919f, .3127f,  .5822f };
  auto &camera = f.xyz_to_camera.emplace (matrix);
  for (auto &v : camera)
    v *= float (d.between (.95, 1.05));
  // some of them are of no possible light
  const auto neutral = [&] { return std::exp2 (d.number (-4, 1)); };
  const float red = neutral (), blue = neutral ();
  f.as_shot_neutral = { red, 1, blue };
  if (kind == input_kind::four_color)
    {
      // Canon PowerShot G1, in dcraw's order green, magenta, cyan and yellow
      camera = { -.4778f, .9467f,  .2172f, .4743f, -.1141f,
                 .4344f,  -.5146f, .9908f, .6077f };
      f.cfa = { { 0, 1, 3, 2 } };
      f.fourth
          = fourth_channel{ { -.1566f, 1.1051f, .0557f }, d.number (.3, .9) };
      return f;
    }
  if (d.one_in (2))
    f.dng = _any_dng (d, camera);
  return f;
}

static std::string
_describe (const drawn_shape &shape)
{
  if (const auto *e = std::get_if<ellipse> (&shape))
    return std::format ("ellipse{{{{{},{}}},{},{},{},{},{}}}", e->center.x,
                        e->center.y, e->rx, e->ry, e->angle, e->border,
                        e->proportional);
  if (const auto *g = std::get_if<gradient> (&shape))
    return std::format ("gradient{{{{{},{}}},{},{},{},{}}}", g->center.x,
                        g->center.y, g->angle, g->width, g->curvature,
                        g->sigmoid);
  const auto &s = std::get<stroke> (shape);
  std::string text = "stroke{{";
  const auto handle = [] (const std::optional<mask_point> &p)
    { return p ? std::format (",{{{},{}}}", p->x, p->y) : ",{}"; };
  for (const auto &k : s.knots)
    text += std::format ("{{{{{},{}}},{},{},{}{}{}}}", k.point.x, k.point.y,
                         k.radius, k.hardness, k.density, handle (k.in),
                         handle (k.out));
  return text + std::format ("}},{}}}", s.closed);
}

static std::string
_describe (const field_value &value)
{
  return std::visit (
      [] (const auto &v) -> std::string
        {
          using T = std::remove_cvref_t<decltype (v)>;
          if constexpr (std::is_same_v<T, std::string>)
            return '"' + v + '"';
          else if constexpr (std::is_same_v<T, std::vector<float>>)
            {
              std::string text = "{";
              for (const auto x : v)
                text += std::format ("{} ", x);
              return text + "}";
            }
          else if constexpr (std::is_same_v<T, drawn_shape>)
            return _describe (v);
          else if constexpr (std::is_same_v<T, std::vector<operation_record>>)
            {
              std::string text = "{";
              for (const auto &entry : v)
                text += "{" + describe (entry.fields) + "}";
              return text + "}";
            }
          else if constexpr (std::is_same_v<T, layer_source>)
            return std::format ("layer{{{},{}}}",
                                v.revision ? v.revision->value : -1,
                                v.through ? v.through->value : -1);
          else if constexpr (std::is_same_v<T, std::optional<asset_id>>)
            return v ? "asset" : "none";
          else
            return std::format ("{}", v);
        },
      value);
}

std::string
describe (const operation_fields &fields)
{
  std::string text;
  for (const auto &[key, value] : fields)
    text += std::format ("{}{}={}", text.empty () ? "" : " ", key,
                         _describe (value));
  return text;
}

std::string
describe (const operation_values &values)
{
  return values.name + ": " + describe (values.fields);
}
}
