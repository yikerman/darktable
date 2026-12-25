/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/calibration.h"
#include "dt_hl_chart_compare_cpu.h"
#include "dt_hl_colorchecker_cpu.h"
#include "runtime/point.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace dt::chart
{
namespace
{
constexpr std::string_view columns
    = "patch;L_source;a_source;b_source;L_reference;a_reference;b_reference";
constexpr int max_nodes = 20;

void
_require (bool condition)
{
  if (!condition)
    throw std::invalid_argument ("invalid chart measurements");
}

void
_validate (const calibration &value)
{
  const auto valid_text = [] (const std::string &s)
    { return s.find_first_of ("\r\n\0", 0, 3) == s.npos; };
  _require (valid_text (value.name) && valid_text (value.description)
            && !value.patches.empty () && value.patches.size () <= 65536);
  std::set<std::string_view> ids;
  for (const auto &p : value.patches)
    {
      _require (!p.name.empty () && valid_text (p.name)
                && p.name.find (';') == p.name.npos
                && ids.insert (p.name).second);
      for (const auto &color : { p.source, p.reference })
        for (float v : color)
          _require (std::isfinite (v));
    }
  const auto &t = value.tone;
  if (t.empty ())
    return;
  _require (t.size () >= 4 && t.size () % 2 == 0 && t.size () <= 2 * max_nodes
            && t[0] == 0 && t[1] == 0 && t[t.size () - 2] == 1
            && t.back () == 1 && value.patches.size () <= max_anchors);
  for (std::size_t i = 2; i < t.size (); i += 2)
    _require (t[i] > t[i - 2] && t[i + 1] > t[i - 1]);
}

std::vector<float>
_numbers (std::string_view line)
{
  std::vector<float> result;
  while (!line.empty ())
    {
      _require (line.front () == ';');
      line.remove_prefix (1);
      while (!line.empty () && (line.front () == ' ' || line.front () == '\t'))
        line.remove_prefix (1);
      float value;
      const auto [end, status]
          = std::from_chars (line.data (), line.data () + line.size (), value);
      _require (status == std::errc{} && std::isfinite (value)
                && result.size () < 2 * max_nodes);
      result.push_back (value);
      line.remove_prefix (end - line.data ());
    }
  return result;
}

// CIE 15, from L* to Y
double
_luminance (double lightness)
{
  const double t = (lightness + 16) / 116;
  return t > 6. / 29 ? t * t * t : lightness * 27 / 24389;
}

// the same color with all of its light multiplied
lab
_multiplied (const lab &color, double factor)
{
  const auto encode = [&] (double light)
    {
      return light > 216. / 24389 ? std::cbrt (light)
                                  : (light * 24389 / 27 + 16) / 116;
    };
  const auto decode = [] (double t)
    { return t > 6. / 29 ? t * t * t : (116 * t - 16) * 27 / 24389; };
  const double y = (color[0] + 16) / 116, x = y + color[1] / 500,
               z = y - color[2] / 200;
  const double fx = encode (decode (x) * factor),
               fy = encode (decode (y) * factor),
               fz = encode (decode (z) * factor);
  return { float (116 * fy - 16), float (500 * (fx - fy)),
           float (200 * (fy - fz)) };
}

// pool neighboring gray measurements that disagree on their ordering.
// strictly increasing knots make the compensation invertible
std::vector<float>
_curve (const calibration &raw)
{
  struct pool
  {
    double x, y, weight;
  };
  std::vector<pool> samples;
  const auto neutral = [] (const lab &v)
    { return v[0] > 0 && v[0] < 100 && v[1] * v[1] + v[2] * v[2] < 15; };
  for (const auto &p : raw.patches)
    if (neutral (p.source) && neutral (p.reference))
      samples.push_back (
          { _luminance (p.source[0]), _luminance (p.reference[0]), 1 });
  std::ranges::sort (samples, {}, &pool::x);
  std::vector<pool> blocks;
  for (auto p : samples)
    {
      while (!blocks.empty ())
        {
          const auto &last = blocks.back ();
          if (last.x < p.x && last.y < p.y)
            break;
          const double t = last.weight / (p.weight + last.weight);
          p = { std::lerp (p.x, last.x, t), std::lerp (p.y, last.y, t),
                p.weight + last.weight };
          blocks.pop_back ();
        }
      blocks.push_back (p);
    }
  std::vector<float> t{ 0.f, 0.f };
  const auto count = std::min<std::size_t> (max_nodes - 2, blocks.size ());
  for (std::size_t i = 0; i < count; ++i)
    {
      const auto &v = blocks[(2 * i + 1) * blocks.size () / (2 * count)];
      if (float (v.x) > t[t.size () - 2] && float (v.y) > t.back ()
          && float (v.x) < 1 && float (v.y) < 1)
        t.insert (t.end (), { float (v.x), float (v.y) });
    }
  t.insert (t.end (), { 1.f, 1.f });
  return t;
}

// the color that the curve turns into this one
lab
_before (const std::vector<float> &t, const lab &color)
{
  const double y = _luminance (color[0]);
  if (y <= 0 || y >= 1)
    return color;
  std::size_t i = 3;
  while (t[i] < y)
    i += 2;
  const double x
      = std::lerp (t[i - 3], t[i - 1], (y - t[i - 2]) / (t[i] - t[i - 2]));
  return _multiplied (color, x / y);
}
}

calibration
read_csv (std::istream &stream)
{
  calibration result;
  std::string line;
  const auto next = [&]
    {
      if (!std::getline (stream, line))
        return false;
      if (line.ends_with ('\r'))
        line.pop_back ();
      return true;
    };
  _require (next () && line.starts_with ("name;"));
  result.name = line.substr (5);
  _require (next () && line.starts_with ("description;"));
  result.description = line.substr (12);
  _require (next ());
  if (line.starts_with ("num_gray;"))
    _require (next ());
  if (line.starts_with ("tone;"))
    {
      result.tone = _numbers (std::string_view (line).substr (4));
      _require (next ());
    }
  _require (line == columns);
  while (next ())
    {
      const auto pos = line.find (';');
      _require (pos != line.npos && result.patches.size () < 65536);
      auto n = _numbers (std::string_view (line).substr (pos));
      _require (n.size () == 6);
      result.patches.push_back ({ line.substr (0, pos),
                                  { n[0], n[1], n[2] },
                                  { n[3], n[4], n[5] } });
    }
  _require (stream.eof () && !stream.bad ());
  _validate (result);
  return result;
}

void
write_csv (std::ostream &stream, const calibration &value)
{
  _validate (value);
  std::ostringstream body;
  body.imbue (std::locale::classic ());
  body << std::setprecision (std::numeric_limits<float>::max_digits10)
       << "name;" << value.name << "\ndescription;" << value.description
       << '\n';
  if (!value.tone.empty ())
    {
      body << "tone";
      for (float v : value.tone)
        body << ';' << v;
      body << '\n';
    }
  body << columns << '\n';
  for (const auto &p : value.patches)
    {
      body << p.name;
      for (const auto &color : { p.source, p.reference })
        for (float v : color)
          body << ';' << v;
      body << '\n';
    }
  if (!(stream << body.view ()))
    throw std::runtime_error ("cannot write chart calibration");
}

std::vector<difference>
differences (const calibration &raw, const calibration *correction)
{
  _validate (raw);
  _require (raw.tone.empty ());
  const int n = int (raw.patches.size ());
  const pixel_rect rect{ 0, 0, n, 1 };
  auto src = image_buffer::allocate (
      rect, { color_model::lab, channel_role::alpha });
  auto dst = image_buffer::allocate (rect, src.format ());
  for (int i = 0; i < n; ++i)
    {
      std::ranges::copy (raw.patches[i].source, &src (i, 0, 0));
      std::ranges::copy (raw.patches[i].reference, &dst (i, 0, 0));
      src (i, 0, 3) = dst (i, 0, 3) = 1;
    }
  std::vector<float> tone{ 0, 0, 1, 1 };
  if (correction)
    {
      _validate (*correction);
      auto table = checker_table (correction->patches);
      Halide::Runtime::Buffer<float> coeffs (table.data (),
                                             int (table.size ()));
      auto corrected = image_buffer::allocate (rect, src.format ());
      if (dt_hl_colorchecker_cpu (src.raw (), coeffs,
                                  int (correction->patches.size ()),
                                  corrected.raw ()))
        throw std::runtime_error ("chart correction failed");
      src = std::move (corrected);
      if (!correction->tone.empty ())
        tone = correction->tone;
    }
  Halide::Runtime::Buffer<float> curve (tone.data (), 2,
                                        int (tone.size () / 2)),
      data (5, n);
  const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).from_xyz;
  if (dt_hl_chart_compare_cpu (src.raw (), dst.raw (), curve, m[0], m[1], m[2],
                               m[3], m[4], m[5], m[6], m[7], m[8], data))
    throw std::runtime_error ("chart comparison failed");
  std::vector<difference> values;
  for (int i = 0; i < n; ++i)
    values.push_back ({ data (0, i),
                        data (1, i),
                        { data (2, i), data (3, i), data (4, i) } });
  return values;
}

calibration
fit (const calibration &raw, std::size_t max_patches)
{
  _validate (raw);
  _require (raw.tone.empty () && max_patches >= 3
            && max_patches <= max_anchors);
  calibration out{ raw.name, raw.description, {}, _curve (raw) };
  std::map<lab, lab> samples;
  std::set<std::string> names;
  for (const auto &p : raw.patches)
    {
      const auto [it, inserted] = samples.emplace (p.source, p.reference);
      if (!inserted && it->second != p.reference)
        throw std::invalid_argument ("conflicting chart targets");
      names.insert (p.name);
    }
  // keep neutral highlights constrained above the photographed range
  for (const float l : { 100.f, 200.f })
    {
      const lab white{ l, 0, 0 };
      std::string name = l == 100 ? "white" : "hdr";
      while (names.contains (name))
        name += '_';
      auto it = samples.find (white);
      if (it == samples.end ())
        out.patches.push_back ({ name, white, white });
      else
        {
          auto p = *std::ranges::find (raw.patches, white, &patch::source);
          p.reference = _before (out.tone, p.reference);
          out.patches.push_back (p);
          samples.erase (it);
        }
    }
  // greedily minimize the worst residual using the same evaluator as the
  // operation
  while (!samples.empty () && out.patches.size () < max_patches)
    {
      const auto errors = differences (raw, &out);
      std::size_t best = raw.patches.size ();
      for (std::size_t i = 0; i < raw.patches.size (); ++i)
        if (samples.contains (raw.patches[i].source)
            && (best == raw.patches.size ()
                || errors[i].cie2000 > errors[best].cie2000))
          best = i;
      auto p = raw.patches.at (best);
      p.reference = _before (out.tone, p.reference);
      samples.erase (p.source);
      out.patches.push_back (std::move (p));
    }
  return out;
}
}
