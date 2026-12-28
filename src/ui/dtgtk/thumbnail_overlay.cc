/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/thumbnail_overlay.hpp"

#include "catalog/variables.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>

namespace dt
{
std::filesystem::path
voice_note (const std::filesystem::path &photo)
{
  if (photo.empty ())
    return {};
  auto file = photo;
  std::error_code error;
  for (const auto *extension : { ".wav", ".WAV" })
    if (std::filesystem::is_regular_file (file.replace_extension (extension),
                                          error))
      return file;
  return {};
}

void
paint_star (cairo_t *cr, bool filled)
{
  for (int i = 0; i < 10; ++i)
    {
      const double angle = G_PI * i / 5;
      const double radius = (i % 2) ? .19 : .47;
      cairo_line_to (cr, .5 + radius * std::sin (angle),
                     .5 - radius * std::cos (angle));
    }
  cairo_close_path (cr);
  if (filled)
    cairo_fill (cr);
  else
    cairo_stroke (cr);
}

void
paint_label (cairo_t *cr, int label)
{
  if (label < 5)
    {
      const auto rgb = label_colors[label];
      cairo_set_source_rgb (cr, (rgb >> 16) / 255., ((rgb >> 8) & 255) / 255.,
                            (rgb & 255) / 255.);
    }
  cairo_arc (cr, .5, .5, .42, 0, 2 * G_PI);
  if (label < 5)
    cairo_fill (cr);
  else
    {
      cairo_move_to (cr, .05, .95);
      cairo_line_to (cr, .95, .05);
      cairo_stroke (cr);
    }
}

namespace
{
struct placement
{
  bool block;
  double width, unit, y;

  placement (overlay_mode mode, int w, int h)
      : block (mode == overlay_mode::block),
        width (block ? std::min (252, w) : w),
        unit (std::min (block ? 31. : 22., width / 9.4)),
        y (block ? std::min (72., h - unit) : h - unit / 2)
  {
  }

  double
  star (int i) const
  {
    return width * .5 + (i - 3) * unit;
  }
};
}

std::string
thumbnail_overlay::hit (int w, int h, double x, double y) const
{
  if (!visible)
    return {};
  placement p (options.mode, w, h);
  if (std::abs (y - p.y) <= p.unit * .6)
    {
      if (x <= p.unit * 1.3)
        return "rate/reject";
      for (int i = 1; i <= 5; ++i)
        if (std::abs (x - p.star (i)) <= p.unit / 2)
          return "rate/" + std::to_string (i);
      if (x >= p.width - 1.3 * p.unit && x <= p.width)
        return "label";
    }
  if (y < p.unit * 1.4 && x <= p.width)
    {
      if (row.group_size > 1 && x >= p.width - p.unit)
        return "group";
      if (!details.voice.empty () && x >= p.width - 2 * p.unit
          && x < p.width - p.unit)
        return "voice";
    }
  return {};
}

void
thumbnail_overlay::draw (GtkDrawingArea *area, cairo_t *cr, int w, int h) const
{
  if (!details.regions.empty ())
    {
      auto *picture = gtk_widget_get_prev_sibling (GTK_WIDGET (area));
      graphene_rect_t box;
      if (!gtk_widget_compute_bounds (picture, GTK_WIDGET (area), &box))
        return;
      const double aspect = gdk_paintable_get_intrinsic_aspect_ratio (
          gtk_picture_get_paintable (GTK_PICTURE (picture)));
      const double width
          = std::min (double (box.size.width), box.size.height * aspect),
          height = width / aspect;
      cairo_save (cr);
      cairo_translate (cr, box.origin.x + (box.size.width - width) / 2,
                       box.origin.y + (box.size.height - height) / 2);
      cairo_rectangle (cr, 0, 0, width, height);
      cairo_clip (cr);
      for (const auto &region : details.regions)
        {
          cairo_save (cr);
          cairo_translate (cr, region.x * width, region.y * height);
          cairo_save (cr);
          cairo_scale (cr, std::max (1., region.rx * width),
                       std::max (1., region.ry * height));
          cairo_arc (cr, 0, 0, 1., 0, 2 * G_PI);
          cairo_restore (cr);
          cairo_set_source_rgb (cr, .1, .1, .1);
          cairo_stroke_preserve (cr);
          constexpr double dash = 3;
          cairo_set_dash (cr, &dash, 1, 0);
          cairo_set_source_rgb (cr, region.coarse ? .1 : region.intensity, .1,
                                region.coarse ? region.intensity : .1);
          cairo_stroke (cr);
          cairo_restore (cr);
        }
      cairo_restore (cr);
    }
  if (!visible)
    return;
  const placement p (options.mode, w, h);
  const double u = p.unit;
  const auto color = [&] (bool active = false)
    {
      if (active)
        cairo_set_source_rgb (cr, .82, .15, .12);
      else if (p.block)
        cairo_set_source_rgb (cr, .37, .37, .37);
      else
        {
          GdkRGBA fg;
          gtk_widget_get_color (GTK_WIDGET (area), &fg);
          gdk_cairo_set_source_rgba (cr, &fg);
        }
    };
  const auto text = [&] (const std::string &markup, double x, double y,
                         double limit, int pixels = 0)
    {
      g_autoptr (PangoLayout) layout
          = gtk_widget_create_pango_layout (GTK_WIDGET (area), nullptr);
      if (pixels)
        {
          g_autoptr (PangoFontDescription) font = pango_font_description_copy (
              pango_context_get_font_description (
                  pango_layout_get_context (layout)));
          pango_font_description_set_absolute_size (font,
                                                    pixels * PANGO_SCALE);
          pango_layout_set_font_description (layout, font);
        }
      pango_layout_set_markup (layout, markup.c_str (), -1);
      pango_layout_set_width (layout, std::max (1., limit) * PANGO_SCALE);
      pango_layout_set_ellipsize (layout, PANGO_ELLIPSIZE_END);
      cairo_move_to (cr, x, y);
      pango_cairo_show_layout (cr, layout);
    };
  if (p.block)
    {
      cairo_set_source_rgba (cr, .89, .89, .89, .82);
      cairo_rectangle (cr, 0, 0, p.width, 122);
      cairo_fill (cr);
    }
  color ();
  if (!p.block)
    {
      const bool filmstrip
          = gtk_widget_has_css_class (GTK_WIDGET (area), "filmstrip");
      const auto ext = row.path.extension ().string ();
      if (ext.size () > 1 && g_utf8_validate (ext.c_str (), -1, nullptr))
        {
          g_autofree char *upper = g_utf8_strup (ext.c_str () + 1, -1);
          g_autofree char *safe = g_markup_escape_text (upper, -1);
          std::string mode = std::string_view (upper) == "JPG"   ? "JPEG"
                             : std::string_view (upper) == "TIF" ? "TIFF"
                                                                 : safe;
          if (details.monochrome)
            mode += " B&amp;W";
          text (mode, 2, 0, p.width / 2,
                filmstrip ? std::min (22, h / 11) : 0);
        }
    }
  if (p.block)
    text (details.text, 10, 10, p.width - 15);
  if (p.block)
    text (scale ? std::format ("{:.0f}%", 100 * scale) : _ ("fit"),
          p.width - 60, 93, 58);
  if (details.local_copy)
    {
      cairo_move_to (cr, p.width - u * .55, 0);
      cairo_line_to (cr, p.width, u * .55);
      cairo_line_to (cr, p.width, 0);
      cairo_close_path (cr);
      cairo_fill (cr);
    }
  if (row.group_size > 1)
    text (row.id == row.leader ? "<b>G</b>" : "G", p.width - u, 0, u);
  if (!details.voice.empty ())
    text ("▶", p.width - 2 * u, 0, u);

  color (row.rejected || hover == "rate/reject");
  cairo_set_line_width (cr, 1.1);
  const double r = u * .34;
  cairo_new_path (cr);
  cairo_arc (cr, u * .53, p.y, r, 0, 2 * G_PI);
  cairo_move_to (cr, u * .53 - r / 2, p.y - r / 2);
  cairo_line_to (cr, u * .53 + r / 2, p.y + r / 2);
  cairo_move_to (cr, u * .53 + r / 2, p.y - r / 2);
  cairo_line_to (cr, u * .53 - r / 2, p.y + r / 2);
  cairo_stroke (cr);
  for (int i = 1; i <= 5; ++i)
    {
      cairo_save (cr);
      color (hover == "rate/" + std::to_string (i));
      cairo_translate (cr, p.star (i) - u * .43, p.y - u * .43);
      cairo_scale (cr, u * .86, u * .86);
      cairo_set_line_width (cr, .065);
      paint_star (cr, !row.rejected && row.rating >= i);
      cairo_restore (cr);
    }
  for (int label : row.labels)
    {
      cairo_save (cr);
      cairo_translate (cr, p.width - u * (.88 - .31 * (label % 2)),
                       p.y + u * (label / 2 * .31 - .42));
      cairo_scale (cr, u * .33, u * .33);
      paint_label (cr, label);
      cairo_restore (cr);
    }
}
}
