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
#include <variant>

namespace dt::camera
{
namespace
{
constexpr struct
{
  const char *label;
  std::variant<GskBlendMode, cairo_operator_t> op;
} modes[] = { { N_ ("normal"), GSK_BLEND_MODE_DEFAULT },
              { N_ ("xor"), CAIRO_OPERATOR_XOR },
              { N_ ("add"), CAIRO_OPERATOR_ADD },
              { N_ ("saturate"), CAIRO_OPERATOR_SATURATE },
              { N_ ("multiply"), GSK_BLEND_MODE_MULTIPLY },
              { N_ ("screen"), GSK_BLEND_MODE_SCREEN },
              { N_ ("overlay"), GSK_BLEND_MODE_OVERLAY },
              { N_ ("darken"), GSK_BLEND_MODE_DARKEN },
              { N_ ("lighten"), GSK_BLEND_MODE_LIGHTEN },
              { N_ ("color dodge"), GSK_BLEND_MODE_COLOR_DODGE },
              { N_ ("color burn"), GSK_BLEND_MODE_COLOR_BURN },
              { N_ ("hard light"), GSK_BLEND_MODE_HARD_LIGHT },
              { N_ ("soft light"), GSK_BLEND_MODE_SOFT_LIGHT },
              { N_ ("difference"), GSK_BLEND_MODE_DIFFERENCE },
              { N_ ("exclusion"), GSK_BLEND_MODE_EXCLUSION },
              { N_ ("HSL hue"), GSK_BLEND_MODE_HUE },
              { N_ ("HSL saturation"), GSK_BLEND_MODE_SATURATION },
              { N_ ("HSL color"), GSK_BLEND_MODE_COLOR },
              { N_ ("HSL luminosity"), GSK_BLEND_MODE_LUMINOSITY } };

graphene_rect_t
_center (double w, double h)
{
  graphene_rect_t area;
  graphene_rect_init (&area, -.5 * w, -.5 * h, w, h);
  return area;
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
  image = { frame_texture (frame), g_object_unref };
  histogram.reset ();
  for (auto &reading : frame.observations)
    if (reading.request.kind == measurement_kind::histogram)
      histogram = std::get<scope_counts> (reading.values);
}

void
live_view::compare (const render_frame &frame)
{
  reference = { frame_texture (frame), g_object_unref };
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
live_view::paint (GtkSnapshot *snapshot, int width, int height, int density)
{
  if (!image)
    return;
  const double iw = gdk_texture_get_width (image.get ()),
               ih = gdk_texture_get_height (image.get ());
  double w = iw, h = ih;
  if (rotation % 2)
    std::swap (w, h);
  const double fit = std::min (width / w, height / h);
  const double scale = zoom ? std::max (2 * fit, 1. / density) : fit;
  w *= scale;
  h *= scale;
  const auto limit = [] (double size, double screen)
    { return .5 * std::max (0., size - screen); };
  const auto horizontal = limit (w, width), vertical = limit (h, height);
  dx = std::clamp (dx, -horizontal, horizontal);
  dy = std::clamp (dy, -vertical, vertical);
  const auto cx = .5 * width + dx, cy = .5 * height + dy;
  const graphene_point_t center (cx, cy);
  const auto photo = [&] (GtkSnapshot *scene)
    {
      gtk_snapshot_save (scene);
      gtk_snapshot_translate (scene, &center);
      if (mirror)
        gtk_snapshot_scale (scene, -1, 1);
      gtk_snapshot_rotate (scene, rotation * 90);
      const auto rect = _center (iw * scale, ih * scale);
      gtk_snapshot_append_texture (scene, image.get (), &rect);
      gtk_snapshot_restore (scene);
    };
  const bool along_y = side % 2;
  double rw = 0, rh = 0;
  if (!reference)
    photo (snapshot);
  else
    {
      rw = gdk_texture_get_width (reference.get ());
      rh = gdk_texture_get_height (reference.get ());
      const auto ratio = std::min (w / rw, h / rh);
      rw *= ratio;
      rh *= ratio;
      span = along_y ? rh : rw;
      origin = (along_y ? cy : cx) - span / 2;
      const auto overlay = [&] (GtkSnapshot *scene)
        {
          gtk_snapshot_save (scene);
          gtk_snapshot_translate (scene, &center);
          const auto rect = _center (rw, rh);
          if (split)
            {
              auto clip = rect;
              const auto from = side < 2 ? -.5 * span : (divide - .5) * span;
              const auto size = side < 2 ? divide * span : (1 - divide) * span;
              (along_y ? clip.origin.y : clip.origin.x) = from;
              (along_y ? clip.size.height : clip.size.width) = size;
              gtk_snapshot_push_clip (scene, &clip);
            }
          gtk_snapshot_push_opacity (scene, opacity);
          gtk_snapshot_append_texture (scene, reference.get (), &rect);
          gtk_snapshot_pop (scene);
          if (split)
            gtk_snapshot_pop (scene);
          gtk_snapshot_restore (scene);
        };
      if (const auto *blend = std::get_if<GskBlendMode> (&modes[mode].op))
        {
          gtk_snapshot_push_blend (snapshot, *blend);
          photo (snapshot);
          gtk_snapshot_pop (snapshot);
          overlay (snapshot);
          gtk_snapshot_pop (snapshot);
        }
      else
        {
          // GSK blend modes do not include saturate, add or xor
          snapshot_raster (
              snapshot, width, height, density,
              [&] (cairo_t *cr)
                {
                  auto *scene = gtk_snapshot_new ();
                  photo (scene);
                  g_autoptr (GskRenderNode) base
                      = gtk_snapshot_free_to_node (scene);
                  gsk_render_node_draw (base, cr);
                  scene = gtk_snapshot_new ();
                  overlay (scene);
                  g_autoptr (GskRenderNode) top
                      = gtk_snapshot_free_to_node (scene);
                  if (top)
                    {
                      cairo_push_group (cr);
                      gsk_render_node_draw (top, cr);
                      cairo_pop_group_to_source (cr);
                      cairo_set_operator (
                          cr, std::get<cairo_operator_t> (modes[mode].op));
                      cairo_paint (cr);
                    }
                });
        }
    }
  if (!guide && !(reference && split))
    return;
  const auto bounds = GRAPHENE_RECT_INIT (0, 0, float (width), float (height));
  auto *cr = gtk_snapshot_append_cairo (snapshot, &bounds);
  cairo_translate (cr, cx, cy);
  cairo_set_source_rgba (cr, .9, .9, .9, .85);
  if (reference && split)
    {
      const double edge = (divide - .5) * span;
      cairo_move_to (cr, along_y ? -rw / 2 : edge, along_y ? edge : -rh / 2);
      cairo_line_to (cr, along_y ? rw / 2 : edge, along_y ? edge : rh / 2);
      cairo_set_line_width (cr, 1.5);
      cairo_stroke (cr);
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
      cairo_stroke (cr);
    }
  cairo_destroy (cr);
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
