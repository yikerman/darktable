/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/live_view.hpp"
#include "ui/gui/presenter.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>

namespace dt::camera
{
namespace
{
constexpr struct
{
  const char *label;
  cairo_operator_t op;
} modes[] = { { N_ ("normal"), CAIRO_OPERATOR_OVER },
              { N_ ("xor"), CAIRO_OPERATOR_XOR },
              { N_ ("add"), CAIRO_OPERATOR_ADD },
              { N_ ("saturate"), CAIRO_OPERATOR_SATURATE },
              { N_ ("multiply"), CAIRO_OPERATOR_MULTIPLY },
              { N_ ("screen"), CAIRO_OPERATOR_SCREEN },
              { N_ ("overlay"), CAIRO_OPERATOR_OVERLAY },
              { N_ ("darken"), CAIRO_OPERATOR_DARKEN },
              { N_ ("lighten"), CAIRO_OPERATOR_LIGHTEN },
              { N_ ("color dodge"), CAIRO_OPERATOR_COLOR_DODGE },
              { N_ ("color burn"), CAIRO_OPERATOR_COLOR_BURN },
              { N_ ("hard light"), CAIRO_OPERATOR_HARD_LIGHT },
              { N_ ("soft light"), CAIRO_OPERATOR_SOFT_LIGHT },
              { N_ ("difference"), CAIRO_OPERATOR_DIFFERENCE },
              { N_ ("exclusion"), CAIRO_OPERATOR_EXCLUSION },
              { N_ ("HSL hue"), CAIRO_OPERATOR_HSL_HUE },
              { N_ ("HSL saturation"), CAIRO_OPERATOR_HSL_SATURATION },
              { N_ ("HSL color"), CAIRO_OPERATOR_HSL_COLOR },
              { N_ ("HSL luminosity"), CAIRO_OPERATOR_HSL_LUMINOSITY } };

live_view::surface
_surface (const render_frame &frame)
{
  g_autoptr (GdkTexture) texture = frame_texture (frame);
  return texture_surface (texture);
}

void
_draw (cairo_t *cr, const live_view::surface &surface, double scale,
       double opacity)
{
  const auto w = cairo_image_surface_get_width (surface.get ()),
             h = cairo_image_surface_get_height (surface.get ());
  cairo_save (cr);
  cairo_scale (cr, scale, scale);
  cairo_translate (cr, -.5 * w, -.5 * h);
  cairo_rectangle (cr, 0, 0, w, h);
  cairo_clip (cr);
  cairo_set_source_surface (cr, surface.get (), 0, 0);
  cairo_pattern_set_extend (cairo_get_source (cr), CAIRO_EXTEND_PAD);
  cairo_paint_with_alpha (cr, opacity);
  cairo_restore (cr);
}
}

std::vector<const char *>
live_view::operators ()
{
  std::vector<const char *> labels;
  for (auto &m : modes)
    labels.push_back (_ (m.label));
  return labels;
}

void
live_view::show (const render_frame &frame)
{
  image = _surface (frame);
  histogram.reset ();
  for (auto &reading : frame.observations)
    if (reading.request.kind == measurement_kind::histogram)
      histogram = std::get<scope_counts> (reading.values);
}

void
live_view::compare (const render_frame &frame)
{
  reference = _surface (frame);
}

void
live_view::reset_zoom ()
{
  zoom = !zoom;
  dx = dy = 0;
}

void
live_view::drag (drag_phase phase, pointer_sample p)
{
  if (phase == drag_phase::begin)
    {
      press = p;
      start = divide;
      pan_x = dx;
      pan_y = dy;
      const double coord = side % 2 ? p.y : p.x;
      dividing = split && reference
                 && (!zoom || std::abs (coord - origin - divide * span) < 10);
      return;
    }
  if (phase == drag_phase::cancel)
    {
      divide = start;
      dx = pan_x;
      dy = pan_y;
    }
  else if (dividing)
    divide = std::clamp (((side % 2 ? p.y : p.x) - origin) / span, 0., 1.);
  else if (zoom)
    {
      dx = pan_x + (p.x - press.x);
      dy = pan_y + (p.y - press.y);
    }
}

void
live_view::paint (const paint_context &ctx)
{
  if (!image)
    return;
  auto *cr = ctx.cr;
  double w = cairo_image_surface_get_width (image.get ()),
         h = cairo_image_surface_get_height (image.get ());
  if (rotation % 2)
    std::swap (w, h);
  const double fit = std::min (ctx.width / w, ctx.height / h);
  const double scale = zoom ? std::max (2 * fit, 1. / ctx.scale) : fit;
  w *= scale;
  h *= scale;
  const auto limit = [] (double size, double screen)
    { return .5 * std::max (0., size - screen); };
  const auto horizontal = limit (w, ctx.width),
             vertical = limit (h, ctx.height);
  dx = std::clamp (dx, -horizontal, horizontal);
  dy = std::clamp (dy, -vertical, vertical);
  const auto cx = .5 * ctx.width + dx, cy = .5 * ctx.height + dy;
  cairo_save (cr);
  cairo_translate (cr, cx, cy);
  cairo_save (cr);
  if (mirror)
    cairo_scale (cr, -1, 1);
  cairo_rotate (cr, rotation * std::numbers::pi / 2);
  _draw (cr, image, scale, 1);
  cairo_restore (cr);

  if (reference)
    {
      const auto ratio
          = std::min (w / cairo_image_surface_get_width (reference.get ()),
                      h / cairo_image_surface_get_height (reference.get ()));
      const auto rw = ratio * cairo_image_surface_get_width (reference.get ());
      const auto rh
          = ratio * cairo_image_surface_get_height (reference.get ());
      const bool along_y = side % 2;
      span = along_y ? rh : rw;
      origin = (along_y ? cy : cx) - span / 2;
      const double edge = (divide - .5) * span;
      const auto line = [&]
        {
          cairo_move_to (cr, along_y ? -rw / 2 : edge,
                         along_y ? edge : -rh / 2);
          cairo_line_to (cr, along_y ? rw / 2 : edge, along_y ? edge : rh / 2);
        };
      cairo_save (cr);
      if (split)
        {
          const auto from = side < 2 ? -.5 * span : edge;
          const auto size = side < 2 ? divide * span : (1 - divide) * span;
          if (along_y)
            cairo_rectangle (cr, -rw / 2, from, rw, size);
          else
            cairo_rectangle (cr, from, -rh / 2, size, rh);
          cairo_clip (cr);
        }
      cairo_set_operator (cr, modes[mode].op);
      _draw (cr, reference, ratio, opacity);
      cairo_restore (cr);
      if (split)
        {
          line ();
          cairo_set_line_width (cr, 1.5);
          cairo_set_source_rgba (cr, .9, .9, .9, .85);
          cairo_stroke (cr);
        }
    }
  if (guide)
    {
      const auto divisions = guide == 1 ? 3 : guide == 2 ? 2 : 8;
      for (int i = 1; i < divisions; ++i)
        {
          const double f = double (i) / divisions - .5;
          cairo_move_to (cr, w * f, -h / 2);
          cairo_line_to (cr, w * f, h / 2);
          cairo_move_to (cr, -w / 2, h * f);
          cairo_line_to (cr, w / 2, h * f);
        }
      cairo_set_line_width (cr, 1);
      cairo_set_source_rgba (cr, .9, .9, .9, .6);
      cairo_stroke (cr);
    }
  cairo_restore (cr);
}

void
live_view::scope (const paint_context &ctx) const
{
  if (!histogram)
    return;
  const auto peak = *std::ranges::max_element (histogram->values ());
  if (!peak)
    return;
  cairo_set_line_width (ctx.cr, 1);
  for (int c = 0; c < 3; ++c)
    {
      cairo_set_source_rgba (ctx.cr, c == 0, c == 1, c == 2, .85);
      for (int i = 0; i < scope_counts::bins; ++i)
        cairo_line_to (ctx.cr, i * (ctx.width - 1.) / (scope_counts::bins - 1),
                       (ctx.height - 1.)
                           * (1. - double (histogram->at (c, i)) / peak));
      cairo_stroke (ctx.cr);
    }
}
}
