/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"
#include "runtime/matrix.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace dt::ops
{
using matrix = ashift_warp::matrix;
using s = ashift_settings;

static matrix
_product (const matrix &a, const matrix &b)
{
  return std::bit_cast<matrix> (
      product (std::bit_cast<cmsMAT3> (a), std::bit_cast<cmsMAT3> (b)));
}

static matrix
_translation (double x, double y)
{
  return { 1, 0, x, 0, 1, y, 0, 0, 1 };
}

static double
_weight (const matrix &m, pixel_point p)
{
  return m[6] * p.x + m[7] * p.y + m[8];
}

pixel_point
project_ashift (const matrix &m, pixel_point p)
{
  const double z = _weight (m, p);
  return { (m[0] * p.x + m[1] * p.y + m[2]) / z,
           (m[3] * p.x + m[4] * p.y + m[5]) / z };
}

matrix
ashift_matrix (const s &p, pixel_rect bounds)
{
  // ShiftN operates in y,x order until the horizontal correction
  const bool specific = p.mode == ashift_lens::specific;
  const auto axis = [&] (double amount, double length, double cross)
    {
      const double k = std::exp (amount);
      double r = 1;
      if (specific)
        {
          const double focal
              = p.f_length * p.crop_factor / (7.2 * (1 + length / cross));
          const double angle
              = std::clamp (std::atan (focal * (k - 1) / (k + 1)), -1.5, 1.5);
          r = std::max (.1, 1 - p.orthocorr * .01 * (1 - std::cos (angle)));
        }
      const double half = cross * .5;
      return matrix{ k,
                     0,
                     0,
                     half * (k - 1) / length,
                     2 * k * r / (k + 1),
                     half * (1 - 2 * k * r / (k + 1)),
                     (k - 1) / length,
                     0,
                     1 };
    };
  const double w = bounds.width, h = bounds.height;
  const double phi = p.rotation * std::numbers::pi / 180;
  const double c = std::cos (phi), t = std::sin (phi);
  const double a = std::sqrt (specific ? p.aspect : 1.);
  const matrix rotate{ c, -t, .5 * (w * (1 - c) + h * t),
                       t, c,  .5 * (h * (1 - c) - w * t),
                       0, 0,  1 };
  const matrix shear{ p.shear, 1, 0, 1, p.shear, 0, 0, 0, 1 };
  const matrix swap{ 0, 1, 0, 1, 0, 0, 0, 0, 1 };
  const auto vertical
      = _product (axis (p.lensshift_v, h, w), _product (shear, rotate));
  const auto horizontal
      = _product (axis (p.lensshift_h, w, h), _product (swap, vertical));
  // normalize the two shift factors to keep the determinant above the
  // absolute singularity threshold of the matrix inverse
  const double z = std::exp (-double (p.lensshift_v) - p.lensshift_h);
  return _product ({ a * z, 0, 0, 0, z / a, 0, 0, 0, z }, horizontal);
}

static bool
_neutral (const s &p)
{
  return std::max (
             { std::abs (p.rotation), std::abs (p.lensshift_v),
               std::abs (p.lensshift_h), std::abs (p.shear),
               p.mode == ashift_lens::generic ? 0.f : std::abs (p.aspect - 1),
               p.cl, p.ct, 1 - p.cr, 1 - p.cb })
         < 1e-4f;
}

ashift_settings
ashift_uncropped (s p)
{
  p.cl = p.ct = 0;
  p.cr = p.cb = 1;
  return p;
}

static std::pair<double, double>
_range (const matrix &m, double w, double h)
{
  const double dx = m[6] * w, dy = m[7] * h;
  return { m[8] + std::min (0., dx) + std::min (0., dy),
           m[8] + std::max (0., dx) + std::max (0., dy) };
}

bool
ashift_valid (const s &p, pixel_rect bounds)
{
  const auto [lo, hi]
      = _range (ashift_matrix (p, bounds), bounds.width, bounds.height);
  return lo > 0 || hi < 0;
}

static std::expected<std::optional<ashift_warp>, const char *>
_solve (const s &p, pixel_rect b, double scale)
{
  auto m = ashift_matrix (p, b);
  auto [lo, hi] = _range (m, b.width, b.height);
  if (lo <= 0 && hi >= 0)
    return std::unexpected (N_ ("part of the image would project to infinity, "
                                "reduce the rotation or lens shift"));
  if (_neutral (p))
    return {};
  if (hi < 0)
    {
      for (auto &e : m)
        e = -e;
      std::tie (lo, hi) = std::pair{ -hi, -lo };
    }
  double left = INFINITY, top = INFINITY, right = -INFINITY,
         bottom = -INFINITY;
  for (double x : { 0., b.width - scale })
    for (double y : { 0., b.height - scale })
      {
        const auto q = project_ashift (m, { x, y });
        left = std::min (left, q.x);
        right = std::max (right, q.x);
        top = std::min (top, q.y);
        bottom = std::max (bottom, q.y);
      }
  const double w
      = scale * std::floor (((right - left) / scale + 1) * (p.cr - p.cl));
  const double h
      = scale * std::floor (((bottom - top) / scale + 1) * (p.cb - p.ct));
  if (w < 4 * scale || h < 4 * scale)
    return std::unexpected (
        N_ ("the perspective crop must be at least 4 by 4 pixels"));
  if (w > INT_MAX || h > INT_MAX)
    return std::unexpected (
        N_ ("the perspective correction exceeds the image size limit"));
  // crop offsets refer to the integral raster that is actually delivered
  const double offset = .5 * (1 - scale);
  const matrix local
      = _product (_translation (-left - w * p.cl / (p.cr - p.cl) - offset,
                                -top - h * p.ct / (p.cb - p.ct) - offset),
                  m);
  const matrix projected
      = _product (local, _translation (offset - b.x, offset - b.y));
  const auto back
      = std::bit_cast<matrix> (inverse (std::bit_cast<cmsMAT3> (projected)));
  return ashift_warp{ projected,
                      back,
                      { 0, 0, std::max (1, int (std::round (w))),
                        std::max (1, int (std::round (h))) },
                      lo,
                      hi,
                      { b.x + b.width * .5, b.y + b.height * .5 } };
}

grid_map
ashift_settings::axes (pixel_rect input, int exif) const
{
  const int orientation = original_axes ? exif : 1;
  const auto camera = grid_map (input, orientation).bounds ();
  return { camera, orientation, { 1, -double (input.x), -double (input.y) } };
}

static matrix
_on_grid (const matrix &m, const grid_map &input, const grid_map &output)
{
  const auto a = input.reverse ({}), b = output.forward ({});
  const double x = input.dx / input.grid.scale,
               y = input.dy / input.grid.scale;
  const double u = output.dx * output.grid.scale,
               v = output.dy * output.grid.scale;
  const matrix in = input.transpose ? matrix{ 0, x, a.x, y, 0, a.y, 0, 0, 1 }
                                    : matrix{ x, 0, a.x, 0, y, a.y, 0, 0, 1 };
  const matrix out = output.transpose
                         ? matrix{ 0, v, b.x, u, 0, b.y, 0, 0, 1 }
                         : matrix{ u, 0, b.x, 0, v, b.y, 0, 0, 1 };
  return _product (out, _product (m, in));
}

static void
_reframe (ashift_warp &warp, const grid_map &in, const grid_map &out)
{
  warp.forward = _on_grid (warp.forward, in, out);
  warp.reverse = _on_grid (warp.reverse, out, in);
  warp.center = in.forward (warp.center);
  warp.output = tag<space::output> (out.bounds ());
}

std::expected<std::optional<ashift_warp>, const char *>
solve_ashift (const s &p, pixel_rect b, double scale, int exif)
{
  if (!p.original_axes || exif == 1)
    return _solve (p, b, scale);
  // ashift precedes flip in iop_order.c:328-329. measure the crop on
  // that raster before orienting its integral extent and sample centers
  const auto in = p.axes (b, exif);
  auto result = _solve (p, in.area, scale);
  if (result && *result)
    _reframe (**result, in, grid_map ((**result).output, exif));
  return result;
}

std::optional<ashift_warp>
resolve_ashift (const s &p, pixel_rect b, double scale, int exif)
{
  auto result = solve_ashift (p, b, scale, exif);
  if (!result)
    throw std::invalid_argument (result.error ());
  return *std::move (result);
}

std::optional<ashift_warp>
sampled_ashift (const s &p, const operation_frame &f)
{
  const int exif = f.facts->exif_orientation;
  if (f.uncropped)
    return resolve_ashift (ashift_uncropped (p), f.bounds, f.scale, exif);
  if (!f.native)
    return resolve_ashift (p, f.bounds, f.scale, exif);
  // rounding the input aspect can move a projective pole into the picture
  auto warp = resolve_ashift (p, *f.native, 1, exif);
  if (!warp)
    return {};
  const grid_map in (*f.native, 1,
                     { f.scale, f.native_offset.x, f.native_offset.y });
  const grid_map out (warp->output, 1, { f.scale });
  _reframe (*warp, in, out);
  return warp;
}

frame_change
ashift_warp::geometry () const
{
  // in empty borders an inverse projectivity may run through infinity.
  // continue each ray from a point in the picture affinely beyond the
  // extreme homogeneous weights. the inverse weights are reciprocal
  const auto anchor = project_ashift (forward, center);
  const auto map =
      [] (matrix m, pixel_point center, double low, double high, pixel_point p)
    {
      const double z = _weight (m, p), d = std::clamp (z, low, high);
      return pixel_point{
        (m[0] * p.x + m[1] * p.y + m[2] + center.x * (d - z)) / d,
        (m[3] * p.x + m[4] * p.y + m[5] + center.y * (d - z)) / d
      };
    };
  return {
    output, [=, *this] (point_in<space::input> p)
      { return tag<space::output> (map (forward, anchor, low, high, p)); },
    [=, *this] (point_in<space::output> q)
      {
        return tag<space::input> (map (reverse, center, 1 / high, 1 / low, q));
      }
  };
}

static frame_change
_geometry (const s &p, const operation_frame &f)
{
  const auto warp = sampled_ashift (p, f);
  return warp ? warp->geometry () : unchanged (f.bounds);
}

static input_area
_needs (const s &p, const operation_frame &f, output_area window)
{
  const auto warp = sampled_ashift (p, f);
  return warp ? source_area (warp->geometry (), f.bounds, window, 3)
              : next (window);
}

static bool
_valid (const s &p)
{
  return p.cl < p.cr && p.ct < p.cb && p.lines.size () <= 50
         && (p.quad.empty () || p.quad.size () == 2);
}

ashift_line
ashift_line::in (control_space to, const control_projection &path) const
{
  if (coordinates == to)
    return *this;
  const auto a = path.convert ({ x1, y1 }, to, control_units::axes);
  const auto b = path.convert ({ x2, y2 }, to, control_units::axes);
  const ashift_line line{ float (a.x), float (a.y), float (b.x), float (b.y),
                          to };
  if (to == control_space::original
      && (!path.round_trips ({ x1, y1 }, { line.x1, line.y1 },
                             control_units::axes)
          || !path.round_trips ({ x2, y2 }, { line.x2, line.y2 },
                                control_units::axes)))
    return *this;
  return line;
}

using line = ashift_line;
static std::vector<field<line>>
_line_fields ()
{
  return { { "x1", &line::x1, "x1", -1000, 1000 },
           { "y1", &line::y1, "y1", -1000, 1000 },
           { "x2", &line::x2, "x2", -1000, 1000 },
           { "y2", &line::y2, "y2", -1000, 1000 },
           { .key = "coordinates",
             .value = &line::coordinates,
             .label = N_ ("coordinates"),
             .choices = { N_ ("module input"), N_ ("original image") } } };
}

static void
_input_lines (operation_fields &fields)
{
  for (auto &l : std::get<std::vector<operation_record>> (fields.at ("lines")))
    l.fields.emplace ("coordinates", int (control_space::input));
  auto &value = fields.at ("quad");
  const auto &q = std::get<std::vector<float>> (value);
  if (q.size () != 8)
    throw std::invalid_argument ("invalid perspective rectangle");
  std::vector<operation_record> sides;
  if (std::ranges::any_of (q, [] (float x) { return x != 0; }))
    for (int i : { 0, 4 })
      sides.push_back ({ detail::write (
          _line_fields (), line{ q[i], q[i + 1], q[i + 2], q[i + 3] }) });
  value = std::move (sides);
}

static void
_input_axes (operation_fields &fields)
{
  fields.emplace ("original_axes", false);
}

extern const operation_spec ashift_spec = operation_definition<s>{
  .label = N_ ("rotate and perspective"),
  .model = color_model::rgb,
  .fields
  = { { .key = "rotation",
        .value = &s::rotation,
        .label = N_ ("rotation"),
        .min = -180,
        .max = 180,
        .step = .1,
        .tooltip = N_ ("rotate image\nright-click and drag to define a "
                       "horizontal or vertical line by drawing on the image"),
        .soft_min = -10,
        .soft_max = 10,
        .suffix = "°" },
      { .key = "cropmode",
        .value = &s::cropmode,
        .label = N_ ("automatic cropping"),
        .choices = { N_ ("off"), N_ ("largest area"), N_ ("original format") },
        .tooltip = N_ ("automatically crop to avoid black edges") },
      { .key = "lensshift_v",
        .value = &s::lensshift_v,
        .label = N_ ("lens shift (vertical)"),
        .min = -2,
        .max = 2,
        .step = .001,
        .digits = 3,
        .tooltip = N_ ("apply lens shift correction in one direction"),
        .soft_min = -1,
        .soft_max = 1 },
      { .key = "lensshift_h",
        .value = &s::lensshift_h,
        .label = N_ ("lens shift (horizontal)"),
        .min = -2,
        .max = 2,
        .step = .001,
        .digits = 3,
        .tooltip = N_ ("apply lens shift correction in one direction"),
        .soft_min = -1,
        .soft_max = 1 },
      { .key = "shear",
        .value = &s::shear,
        .label = N_ ("shear"),
        .min = -.5,
        .max = .5,
        .step = .001,
        .digits = 3,
        .tooltip = N_ ("shear the image along one diagonal"),
        .soft_min = -.2,
        .soft_max = .2 },
      { .key = "mode",
        .value = &s::mode,
        .label = N_ ("lens model"),
        .choices = { N_ ("generic"), N_ ("specific") },
        .tooltip = N_ ("lens model of the perspective correction: generic or "
                       "according to the focal length") },
      { .key = "f_length",
        .value = &s::f_length,
        .label = N_ ("focal length"),
        .min = 1,
        .max = 2000,
        .step = 1,
        .digits = 0,
        .tooltip = N_ ("focal length of the lens, default value set from EXIF "
                       "data if available"),
        .soft_min = 10,
        .soft_max = 1000,
        .suffix = " mm" },
      { .key = "crop_factor",
        .value = &s::crop_factor,
        .label = N_ ("crop factor"),
        .min = .5,
        .max = 10,
        .step = .01,
        .tooltip
        = N_ ("crop factor of the camera sensor, default value set from EXIF "
              "data if available, manual setting is often required"),
        .soft_min = 1,
        .soft_max = 2 },
      { .key = "orthocorr",
        .value = &s::orthocorr,
        .label = N_ ("lens dependence"),
        .max = 100,
        .hidden = true },
      { .key = "aspect",
        .value = &s::aspect,
        .label = N_ ("aspect adjust"),
        .min = .5,
        .max = 2,
        .step = .01,
        .tooltip = N_ ("adjust aspect ratio of image by horizontal and "
                       "vertical scaling") },
      { .key = "cl", .value = &s::cl, .label = N_ ("left"), .hidden = true },
      { .key = "cr", .value = &s::cr, .label = N_ ("right"), .hidden = true },
      { .key = "ct", .value = &s::ct, .label = N_ ("top"), .hidden = true },
      { .key = "cb", .value = &s::cb, .label = N_ ("bottom"), .hidden = true },
      { .key = "lines",
        .value = { &s::lines, _line_fields () },
        .label = N_ ("lines"),
        .hidden = true },
      { .key = "quad",
        .value = { &s::quad, _line_fields () },
        .label = N_ ("rectangle"),
        .hidden = true },
      { .key = "original_axes",
        .value = &s::original_axes,
        .label = N_ ("use original axes"),
        .hidden = true } },
  .needs = _needs,
  .geometry = _geometry,
  .frame_error = [] (const s &p, const operation_frame &frame) -> const char *
    {
      const auto solved = solve_ashift (
          p, frame.native.value_or (frame.bounds),
          frame.native ? 1 : frame.scale, frame.facts->exif_orientation);
      return solved ? nullptr : solved.error ();
    },
  .valid = _valid,
  .order = 15,
  .upgrades = { _input_lines, _input_axes },
  .instances = instance_policy::single
};
}
