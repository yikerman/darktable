/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/layout.h"
#include "codecs/input.h"
#include "dt_hl_chart_sample_cpu.h"
#include "dt_hl_lab_to_rgb_cpu.h"
#include "dt_hl_rgb_to_lab_cpu.h"
#include "runtime/point.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <lcms2.h>
#include <map>
#include <sstream>

namespace dt::chart
{
namespace
{
void
_require (bool condition)
{
  if (!condition)
    throw std::invalid_argument (
        "invalid chart layout or missing reference colors");
}

std::string
_next (std::string name)
{
  for (auto i = name.size (); i-- > 0;)
    {
      char &c = name[i];
      if (c == '9' || c == 'z' || c == 'Z')
        c = c == '9' ? '0' : c - 25;
      else
        {
          ++c;
          return name;
        }
    }
  return (name.front () == '0' ? '1' : name.front ()) + name;
}

std::vector<std::string>
_labels (std::string first, const std::string &last, unsigned limit)
{
  std::vector<std::string> names;
  for (;;)
    {
      _require (!first.empty () && first.length () <= last.size ()
                && names.size () < limit);
      names.push_back (first == "_" ? "" : first);
      if (first == last)
        return names;
      first = _next (first);
    }
}

lab
_from_xyz (lab xyz)
{
  std::array<float, 4> in{ xyz[0], xyz[1], xyz[2], 1 }, out;
  auto source
      = Halide::Runtime::Buffer<float>::make_interleaved (in.data (), 1, 1, 4);
  auto dest = Halide::Runtime::Buffer<float>::make_interleaved (out.data (), 1,
                                                                1, 4);
  if (dt_hl_rgb_to_lab_cpu (source, .01f, 0, 0, 0, .01f, 0, 0, 0, .01f, dest))
    throw std::runtime_error ("chart reference conversion failed");
  return { out[0], out[1], out[2] };
}

quad
_rect (pixel_point a, pixel_point b)
{
  _require (a.x < b.x && a.y < b.y);
  return { { a, { b.x, a.y }, b, { a.x, b.y } } };
}

double
_cross (pixel_point u, pixel_point v)
{
  return u.x * v.y - u.y * v.x;
}

pixel_point
_difference (pixel_point a, pixel_point b)
{
  return { a.x - b.x, a.y - b.y };
}
}

layout
read_cht (std::istream &source)
{
  layout out;
  std::map<std::string, std::size_t> indices;
  std::size_t boxes = 0, expected = 0;
  bool xyz = false;
  double shrink = 0;
  enum
  {
    fields,
    grid,
    skip,
    colors
  } section = fields;
  pixel_point start{ INFINITY, INFINITY }, end{ -INFINITY, -INFINITY };
  auto extend = [&] (pixel_point p)
    {
      start.x = std::min (start.x, p.x);
      start.y = std::min (start.y, p.y);
      end.x = std::max (end.x, p.x);
      end.y = std::max (end.y, p.y);
    };
  std::string line;
  while (std::getline (source, line))
    {
      std::istringstream row (line);
      row.imbue (std::locale::classic ());
      std::string key;
      if (!(row >> key))
        {
          section = fields;
          continue;
        }
      if (key.starts_with ('#'))
        continue;
      if (section == skip)
        continue;
      if (section == colors)
        {
          const auto it = indices.find (key);
          lab color;
          _require (it != indices.end () && expected
                    && (row >> color[0] >> color[1] >> color[2]));
          auto &value = out.cells[it->second].expected;
          _require (!value);
          value = xyz ? _from_xyz (color) : color;
          --expected;
        }
      else if (section == grid && key == "F")
        {
          std::string a, b;
          _require ((row >> a >> b) && a == "_" && b == "_");
          quad mark;
          for (auto &p : mark)
            {
              _require (bool (row >> p.x >> p.y));
              extend (p);
            }
          out.marks.push_back (mark);
        }
      else if (section == grid)
        {
          std::string xs, xe, ys, ye;
          double width, height, x, y, dx, dy;
          _require ((key == "X" || key == "Y" || key == "D")
                    && (row >> xs >> xe >> ys >> ye >> width >> height >> x
                        >> y >> dx >> dy));
          auto horizontal = _labels (xs, xe, boxes),
               vertical = _labels (ys, ye, boxes);
          _require (horizontal.size () * vertical.size () <= boxes);
          for (const auto &v : vertical)
            {
              double left = x;
              for (const auto &u : horizontal)
                {
                  const auto name = key == "Y" ? v + u : u + v;
                  const auto rect
                      = _rect ({ left, y }, { left + width, y + height });
                  extend (rect[0]);
                  extend (rect[2]);
                  if (key == "D")
                    out.marks.push_back (rect);
                  else
                    {
                      _require (
                          !name.empty ()
                          && indices.emplace (name, out.cells.size ()).second);
                      out.cells.push_back ({ name, rect[0], rect[2] });
                    }
                  --boxes;
                  left += dx;
                }
              y += dy;
            }
        }
      else if (key == "BOXES")
        {
          _require (out.cells.empty () && !boxes && (row >> boxes) && boxes
                    && boxes <= 65536);
          section = grid;
        }
      else if (key == "BOX_SHRINK")
        _require ((row >> shrink) && shrink >= 0);
      else if (key == "REF_ROTATION" || key == "XLIST" || key == "YLIST")
        section = skip;
      else if (key == "EXPECTED")
        {
          std::string space;
          _require (!expected && (row >> space >> expected)
                    && (space == "XYZ" || space == "LAB"));
          xyz = space == "XYZ";
          section = colors;
        }
      else
        _require (false);
    }
  _require (source.eof () && !source.bad () && !boxes && !expected
            && !out.cells.empty ());
  const auto size = _difference (end, start);
  _require (std::isfinite (size.x) && std::isfinite (size.y) && size.x > 0
            && size.y > 0);
  const auto normalize = [&] (pixel_point &p)
    { p = { (p.x - start.x) / size.x, (p.y - start.y) / size.y }; };
  out.margin = { shrink / size.x, shrink / size.y };
  for (auto &cell : out.cells)
    {
      normalize (cell.start);
      normalize (cell.end);
    }
  for (auto &mark : out.marks)
    for (auto &point : mark)
      normalize (point);
  return out;
}

std::vector<lab>
read_it8 (const std::filesystem::path &path, const layout &chart)
{
  std::unique_ptr<void, decltype (&cmsIT8Free)> input (
      cmsIT8LoadFromFile (nullptr, path.c_str ()), cmsIT8Free);
  auto *table = input.get ();
  _require (table && cmsIT8TableCount (table) == 1
            && cmsIT8FindDataFormat (table, "SAMPLE_ID") >= 0);
  constexpr std::array xyz{ "XYZ_X", "XYZ_Y", "XYZ_Z" },
      cie{ "LAB_L", "LAB_A", "LAB_B" };
  const bool as_xyz = std::ranges::all_of (
      xyz, [&] (const char *key)
        { return cmsIT8FindDataFormat (table, key) >= 0; });
  std::vector<lab> colors;
  for (const auto &patch : chart.cells)
    {
      lab color;
      for (int c = 0; c < 3; ++c)
        {
          const char *text = cmsIT8GetData (table, patch.name.c_str (),
                                            (as_xyz ? xyz : cie)[c]);
          _require (text);
          const auto end = text + std::char_traits<char>::length (text);
          if (*text == '+')
            ++text;
          const auto result = std::from_chars (text, end, color[c]);
          _require (result.ec == std::errc{} && result.ptr == end
                    && std::isfinite (color[c]));
        }
      colors.push_back (as_xyz ? _from_xyz (color) : color);
    }
  return colors;
}

quad
project (const quad &corners, const quad &points)
{
  for (int i = 0; i < 4; ++i)
    {
      const auto &center = corners[i];
      const auto u = _difference (corners[(i + 1) % 4], center),
                 v = _difference (corners[(i + 3) % 4], center);
      _require (_cross (u, v) > 0);
    }
  // image of the unit square. the fourth corner fixes the projective
  // denominator
  const auto &[a, b, c, d] = corners;
  const auto u = _difference (b, c), v = _difference (d, c),
             w = _difference (_difference (a, b), v);
  const double g = _cross (w, v) / _cross (u, v),
               h = _cross (u, w) / _cross (u, v);
  quad mapped;
  for (int i = 0; i < 4; ++i)
    {
      const auto [x, y] = points[i];
      const double denom = 1 + g * x + h * y;
      _require (denom > 0);
      const auto at = [&] (double p, double q, double r)
        {
          return (p * (1 - x - y) + q * (1 + g) * x + r * (1 + h) * y) / denom;
        };
      mapped[i] = { at (a.x, b.x, d.x), at (a.y, b.y, d.y) };
    }
  return mapped;
}

quad
sample_box (const cell &patch, pixel_point margin, double shrink)
{
  _require (shrink >= 0);
  const double dx = margin.x * shrink, dy = margin.y * shrink;
  return _rect ({ patch.start.x + dx, patch.start.y + dy },
                { patch.end.x - dx, patch.end.y - dy });
}

image_buffer
open_image (const std::filesystem::path &path, bool lab_pfm)
{
  const auto source = pinned_source::read (path);
  if (!source)
    throw std::runtime_error ("cannot read chart image");
  const auto file = decode_source (*source, decode_quality::full,
                                   DT_COLORSPACE_LIN_REC709);
  if (!std::holds_alternative<image_buffer> (file.pixels))
    throw std::invalid_argument ("expected an RGB chart image");
  auto rgb = file.rgb ();
  if (lab_pfm && file.facts.decoder == image_decoder::pfm)
    {
      const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).from_xyz;
      auto converted = image_buffer::allocate (rgb.bounds (), rgb.format ());
      if (dt_hl_lab_to_rgb_cpu (rgb.raw (), m[0], m[1], m[2], m[3], m[4], m[5],
                                m[6], m[7], m[8], converted.raw ()))
        throw std::runtime_error ("chart Lab conversion failed");
      return converted;
    }
  return rgb;
}

std::vector<lab>
sample (const layout &chart, const image_buffer &rgb, const quad &corners,
        double shrink)
{
  _require (rgb.format ().model == color_model::rgb);
  for (auto [x, y] : corners)
    _require (x >= 0 && x <= 1 && y >= 0 && y <= 1);
  const auto r = rgb.bounds ();
  const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).to_xyz;
  std::vector<lab> measurements;
  for (const auto &patch : chart.cells)
    {
      auto q = project (corners, sample_box (patch, chart.margin, shrink));
      for (auto &p : q)
        p = { r.x + p.x * r.width, r.y + p.y * r.height };
      const auto [left, right] = std::ranges::minmax (q, {}, &pixel_point::x);
      const auto [top, bottom] = std::ranges::minmax (q, {}, &pixel_point::y);
      const int x = std::max<double> (r.x, std::floor (left.x)),
                y = std::max<double> (r.y, std::floor (top.y));
      const int x1 = std::min<double> (r.x + r.width, std::ceil (right.x)),
                y1 = std::min<double> (r.y + r.height, std::ceil (bottom.y));
      if (x >= x1 || y >= y1)
        throw std::invalid_argument ("chart patch outside image");
      auto window = rgb.crop ({ x, y, x1 - x, y1 - y });
      Halide::Runtime::Buffer<float> result (4);
      if (dt_hl_chart_sample_cpu (window.raw (), q[0].x, q[0].y, q[1].x,
                                  q[1].y, q[2].x, q[2].y, q[3].x, q[3].y, m[0],
                                  m[1], m[2], m[3], m[4], m[5], m[6], m[7],
                                  m[8], result))
        throw std::runtime_error ("chart measurement failed");
      if (result (3) == 0)
        throw std::invalid_argument ("no sample centers in chart patch");
      measurements.push_back ({ result (0), result (1), result (2) });
    }
  return measurements;
}
}
