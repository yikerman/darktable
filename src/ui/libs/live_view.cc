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
}

void
live_view::compare (const render_frame &frame)
{
  reference = { frame_texture (frame), g_object_unref };
}

void
live_view::rotate_split ()
{
  side = (side + 1) % 4;
  std::swap (divide, cross);
}

void
live_view::drag (drag_phase phase, pointer_sample p)
{
  const double coord = side % 2 ? p.y : p.x;
  const double other = side % 2 ? p.x : p.y;
  if (phase == drag_phase::begin)
    {
      start = divide;
      other_start = cross;
      const auto offset = std::abs (coord - origin - divide * span);
      dividing = split && reference && !zoom && offset < 5;
      if (dividing && std::abs (other - other_origin - cross * other_span) < 7)
        {
          rotate_split ();
          dividing = false;
        }
    }
  else if (dividing)
    {
      divide = phase == drag_phase::cancel
                   ? start
                   : std::clamp ((coord - origin) / span, 0., 1.);
      cross = phase == drag_phase::cancel
                  ? other_start
                  : std::clamp ((other - other_origin) / other_span, 0., 1.);
      dividing = phase == drag_phase::update;
    }
}

void
live_view::paint (GtkSnapshot *snapshot, int width, int height, int density,
                  bool live)
{
  const auto bounds = GRAPHENE_RECT_INIT (0, 0, float (width), float (height));
  constexpr GdkRGBA background{ .2f, .2f, .2f, 1 };
  gtk_snapshot_append_color (snapshot, &background, &bounds);
  if (!image)
    return;
  const double iw = gdk_texture_get_width (image.get ()),
               ih = gdk_texture_get_height (image.get ());
  double w = iw, h = ih;
  if (live && rotation % 2)
    std::swap (w, h);
  const auto available = [] (int span) { return std::max (1, span - 40); };
  const double fit = std::min (available (width) / w, available (height) / h);
  // native zoom changes the camera's crop. each returned pixel occupies
  // one logical pixel on either display density
  const double scale = live && zoom ? 1. : std::min (10., fit);
  w *= scale;
  h *= scale;
  const auto cx = .5 * width, cy = .5 * height;
  const graphene_point_t center (cx, cy);
  const auto photo = [&] (GtkSnapshot *scene)
    {
      gtk_snapshot_save (scene);
      gtk_snapshot_translate (scene, &center);
      if (live && mirror)
        gtk_snapshot_scale (scene, -1, 1);
      if (live)
        gtk_snapshot_rotate (scene, rotation * 90);
      const auto rect = _center (iw * scale, ih * scale);
      gtk_snapshot_append_texture (scene, image.get (), &rect);
      gtk_snapshot_restore (scene);
    };
  const bool along_y = side % 2;
  double rw = 0, rh = 0;
  if (!live || zoom)
    {
      photo (snapshot);
      return;
    }
  if (!reference)
    photo (snapshot);
  else
    {
      rw = gdk_texture_get_width (reference.get ());
      rh = gdk_texture_get_height (reference.get ());
      const auto ratio
          = std::min (std::min<double> (available (width), iw) / rw,
                      std::min<double> (available (height), ih) / rh);
      rw *= ratio;
      rh *= ratio;
      span = along_y ? rh : rw;
      origin = (along_y ? cy : cx) - span / 2;
      other_span = along_y ? rw : rh;
      other_origin = (along_y ? cx : cy) - other_span / 2;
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
  auto *cr = gtk_snapshot_append_cairo (snapshot, &bounds);
  cairo_translate (cr, cx, cy);
  cairo_set_source_rgba (cr, .9, .9, .9, .85);
  if (reference && split)
    {
      const double edge = (divide - .5) * span;
      cairo_move_to (cr, along_y ? -cx : edge, along_y ? edge : -cy);
      cairo_line_to (cr, along_y ? cx : edge, along_y ? edge : cy);
      cairo_set_line_width (cr, .5);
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
}
