/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/watermark.h"

#include <algorithm>
#include <cairo.h>
#include <climits>
#include <cmath>
#include <cstring>
#include <librsvg/rsvg.h>
#include <png.h>
#include <span>
#include <stdexcept>
#include <utility>
#include <variant>

namespace dt
{
namespace
{
using surface
    = std::unique_ptr<cairo_surface_t, decltype (&cairo_surface_destroy)>;
using context = std::unique_ptr<cairo_t, decltype (&cairo_destroy)>;
using document = std::unique_ptr<RsvgHandle, decltype (&g_object_unref)>;
using bytes = std::span<const std::uint8_t>;

cairo_status_t
_read (void *input, unsigned char *destination, unsigned count) noexcept
{
  auto &remaining = *static_cast<bytes *> (input);
  if (count > remaining.size ())
    return CAIRO_STATUS_READ_ERROR;
  std::memcpy (destination, remaining.data (), count);
  remaining = remaining.subspan (count);
  return CAIRO_STATUS_SUCCESS;
}

void
_check (cairo_status_t status)
{
  if (status != CAIRO_STATUS_SUCCESS)
    throw std::invalid_argument (cairo_status_to_string (status));
}

int
_dimension (double value)
{
  if (!(value >= 0 && value <= INT_MAX))
    throw std::invalid_argument ("invalid SVG size");
  return std::max (1L, std::lround (value));
}

pixel_rect
_bounds (RsvgHandle *svg)
{
  double width, height;
  if (!rsvg_handle_get_intrinsic_size_in_pixels (svg, &width, &height))
    {
      // keep subpixel precision for text templates without a declared size
      constexpr RsvgRectangle viewport{ 0, 0, 32767, 32767 };
      RsvgRectangle box;
      if (!rsvg_handle_get_geometry_for_layer (svg, nullptr, &viewport,
                                               nullptr, &box, nullptr))
        throw std::invalid_argument ("cannot measure watermark");
      width = box.width;
      height = box.height;
    }
  return { 0, 0, _dimension (width), _dimension (height) };
}

void
_check_size (double width, double height)
{
  if (!(width <= 32767 && height <= 32767 && width * height <= INT_MAX / 4))
    throw std::invalid_argument ("watermark surface too large");
}

surface
_render (RsvgHandle *svg, pixel_rect bounds, float scale, float margin,
         const decode_admission &scratch)
{
  // text may extend outside the logical box. keep the overhang before rotating
  const float width = std::floor (bounds.width * scale + 3 * margin);
  const float height = std::floor (bounds.height * scale + 3 * margin);
  _check_size (width, height);
  if (scratch)
    scratch (std::size_t (width) * std::size_t (height) * 4);
  surface canvas (cairo_image_surface_create (CAIRO_FORMAT_ARGB32, int (width),
                                              int (height)),
                  cairo_surface_destroy);
  context cr (cairo_create (canvas.get ()), cairo_destroy);
  _check (cairo_status (cr.get ()));
  cairo_translate (cr.get (), margin, margin);
  cairo_scale (cr.get (), scale, scale);
  const RsvgRectangle viewport{ 0, 0, double (bounds.width),
                                double (bounds.height) };
  if (!rsvg_handle_render_document (svg, cr.get (), &viewport, nullptr))
    throw std::invalid_argument ("cannot render SVG watermark");
  _check (cairo_status (cr.get ()));
  return canvas;
}
}

struct watermark_art::image
{
  std::variant<document, surface> content;
};

watermark_art::watermark_art (const pinned_asset &asset,
                              const decode_admission &scratch)
{
  auto input = asset.bytes ();
  if (input.empty ())
    throw std::invalid_argument ("empty watermark");
  if (input.size () >= 8 && png_sig_cmp (input.data (), 0, 8) == 0)
    {
      if (input.size () < 24)
        throw std::invalid_argument ("truncated PNG watermark");
      const auto w = png_get_uint_32 (input.data () + 16);
      const auto h = png_get_uint_32 (input.data () + 20);
      _check_size (w, h);
      if (scratch)
        scratch (std::size_t (w) * h * 4);
      surface png (cairo_image_surface_create_from_png_stream (_read, &input),
                   cairo_surface_destroy);
      _check (cairo_surface_status (png.get ()));
      extent = { 0, 0, cairo_image_surface_get_width (png.get ()),
                 cairo_image_surface_get_height (png.get ()) };
      data = std::make_unique<image> (std::move (png));
    }
  else
    {
      // no base URI, so librsvg cannot load external references
      document svg (
          rsvg_handle_new_from_data (input.data (), input.size (), nullptr),
          g_object_unref);
      if (!svg)
        throw std::invalid_argument ("invalid SVG watermark");
      extent = _bounds (svg.get ());
      data = std::make_unique<image> (std::move (svg));
    }
}

watermark_art::~watermark_art () = default;

std::vector<std::uint32_t>
watermark_art::rasterize (pixel_rect output, float scale, pixel_point origin,
                          double radians, const decode_admission &retain,
                          const decode_admission &scratch) const
{
  output.validate ();
  _check_size (output.width, output.height);
  if (!(scale > 0 && std::isfinite (scale) && std::isfinite (origin.x)
        && std::isfinite (origin.y) && std::isfinite (radians)))
    throw std::invalid_argument ("invalid watermark transform");
  if (retain)
    retain (std::size_t (output.width) * output.height * 4);
  std::vector<std::uint32_t> pixels (std::size_t (output.width)
                                     * output.height);
  surface canvas (cairo_image_surface_create_for_data (
                      reinterpret_cast<unsigned char *> (pixels.data ()),
                      CAIRO_FORMAT_ARGB32, output.width, output.height,
                      4 * output.width),
                  cairo_surface_destroy);
  context cr (cairo_create (canvas.get ()), cairo_destroy);
  _check (cairo_status (cr.get ()));
  cairo_translate (cr.get (), origin.x - output.x, origin.y - output.y);
  cairo_rotate (cr.get (), radians);
  if (auto *svg = std::get_if<document> (&data->content))
    {
      const float margin = std::ceil (3.f * scale);
      auto layer = _render (svg->get (), extent, scale, margin, scratch);
      cairo_set_source_surface (cr.get (), layer.get (), -margin, -margin);
    }
  else
    {
      cairo_scale (cr.get (), scale, scale);
      cairo_set_source_surface (
          cr.get (), std::get<surface> (data->content).get (), 0, 0);
    }
  cairo_paint (cr.get ());
  _check (cairo_status (cr.get ()));
  cairo_surface_flush (canvas.get ());
  return pixels;
}
}
