/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/printing.hpp"
#include "catalog/variables.hpp"
#include "codecs/encoders/pdf.h"
#include "codecs/input.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <glib/gi18n.h>

namespace dt::printing
{
namespace
{
constexpr double mm_per_inch = 25.4;

bool
_valid (margins m)
{
  return m.left >= 0 && m.right >= 0 && m.top >= 0 && m.bottom >= 0;
}

struct rendition
{
  request_ptr request;
  encoded_image pixels;
  placement position;
  pixel_rect original;
};

rendition
_render (const sheet &images, const box &item, double density,
         render_dispatch &engine, std::stop_token stop)
{
  check_canceled (stop);
  const auto &plan = images.plan;
  const auto &photo = images.photos.at (item.version.value ().id);
  const auto &original = photo.resources.originals.at (photo.root->source);
  if (!original)
    throw std::invalid_argument (_ ("original is offline or has changed"));
  const auto decoded = decode_original (*photo.root, photo.resources);
  check_canceled (stop);
  const auto full = photo_bounds (*photo.root, decoded);
  const auto position = place (measure (plan.setup), item, full);
  const auto &p = position.image;
  render_options options{ full };
  options.purpose = render_purpose::export_file;
  options.depth = plan.color.depth;
  options.grid.scale = p.width * density / full.width;
  const auto &colors = plan.color;
  std::optional<pinned_asset> profile;
  if (photo.root->output_profile && !colors.image)
    profile = photo.resources.assets.at (*photo.root->output_profile);
  const auto target
      = bind_delivery (photo.root->output, profile, colors.image);
  validate_color (target, colors);
  if (target.model == color_model::cmyk)
    options.format = { color_model::cmyk, channel_role::ink };

  // keep the same sample lattice as a full print. extreme aspect ratios
  // need only the portion visible through this box, plus fractional edges
  const auto scaled = photo_bounds (*photo.root, decoded, options);
  if (auto i = images.variables.find (item.version.value ().id);
      i != images.variables.end ())
    {
      auto v = *i->second;
      v.crop = { full.width, full.height };
      v.exported = { scaled.width, scaled.height };
      options.variables
          = std::make_shared<const output_variables> (std::move (v));
    }
  const auto crop
      = [] (double start, double length, int extent, double clip, double size)
    {
      const auto project = [&] (double x)
        { return std::clamp ((x - start) / length, 0., 1.) * extent; };
      const int first
          = std::min (extent - 1, int (std::floor (project (clip))));
      const int end
          = std::max (first + 1, int (std::ceil (project (clip + size))));
      return std::pair{ first, end - first };
    };
  const auto &clip = position.clip;
  const auto [x, w] = crop (p.x, p.width, scaled.width, clip.x, clip.width);
  const auto [y, h] = crop (p.y, p.height, scaled.height, clip.y, clip.height);
  options.region = { scaled.x + x, scaled.y + y, w, h };
  const rect visible{ p.x + x * p.width / scaled.width,
                      p.y + y * p.height / scaled.height,
                      w * p.width / scaled.width,
                      h * p.height / scaled.height };
  const auto request
      = capture_request (photo.root, photo.resources, options, target);
  const auto image = engine.render (request, decoded, stop);
  check_canceled (stop);
  return {
    request, print_pixels (*request, image, colors), { visible, clip }, full
  };
}

auto
_filled (const layout &plan)
{
  std::vector<std::size_t> boxes;
  for (std::size_t i = 0; i < plan.boxes.size (); ++i)
    if (plan.boxes[i].version)
      boxes.push_back (i);
  return boxes;
}

std::string
_title (catalog_store &store, const version_info &photo)
{
  const auto facts = read_facts (store, photo.id).metadata;
  if (const auto own = facts.find ("title"); own != facts.end ())
    return own->second;
  const auto shared = read_metadata (store, photo.source);
  if (const auto title = shared.find ("title"); title != shared.end ())
    return title->second;
  const auto place = version_location (store, photo.id);
  return place ? place->filename ().string () : "darktable";
}
}

geometry
measure (const page &p)
{
  auto hardware = p.paper.hardware;
  auto w = p.paper.width, h = p.paper.height;
  if (p.landscape)
    {
      std::swap (w, h);
      hardware
          = { hardware.right, hardware.bottom, hardware.left, hardware.top };
    }
  const auto &m = p.inset;
  if (!(w > 0 && h > 0 && w <= 5080 && h <= 5080 && _valid (m)
        && _valid (hardware))
      || p.dpi < 1 || p.dpi > 5000)
    throw std::invalid_argument (
        _ ("invalid paper size, resolution or margins"));
  const margins effective{ std::max (m.top, hardware.top),
                           std::max (m.right, hardware.right),
                           std::max (m.bottom, hardware.bottom),
                           std::max (m.left, hardware.left) };
  const rect area{ effective.left, effective.top,
                   w - effective.left - effective.right,
                   h - effective.top - effective.bottom };
  if (area.width <= 0 || area.height <= 0)
    throw std::invalid_argument (_ ("margins leave no printable area"));
  return { w, h, area, effective != m };
}

rect
physical (const geometry &sheet, rect area)
{
  if (!(area.x >= 0 && area.y >= 0 && area.width > 0 && area.height > 0
        && area.x + area.width <= 1 + 1e-10
        && area.y + area.height <= 1 + 1e-10))
    throw std::invalid_argument (
        _ ("photo box is outside the printable area"));
  const auto &r = sheet.printable;
  return { r.x + r.width * area.x, r.y + r.height * area.y,
           r.width * area.width, r.height * area.height };
}

placement
place (const geometry &sheet, const box &box, pixel_rect photo)
{
  photo.validate ();
  const auto r = physical (sheet, box.area);
  if (box.anchor < alignment::top_left || box.anchor > alignment::bottom_right)
    throw std::invalid_argument (_ ("invalid photo alignment"));
  const double sx = r.width / photo.width, sy = r.height / photo.height;
  const double scale = box.fill ? std::max (sx, sy) : std::min (sx, sy);
  const double w = photo.width * scale, h = photo.height * scale;
  const double ax = (int (box.anchor) % 3) * .5,
               ay = (int (box.anchor) / 3) * .5;
  return { { r.x + (r.width - w) * ax, r.y + (r.height - h) * ay, w, h }, r };
}

std::vector<box>
arrange (std::span<const version_info> photos, const geometry &sheet)
{
  if (photos.empty ())
    return {};
  const auto &r = sheet.printable;
  const auto n = photos.size ();
  const auto columns = std::size_t (std::clamp (
      std::round (std::sqrt (n * r.width / r.height)), 1., double (n)));
  const auto rows = (n + columns - 1) / columns;
  std::vector<box> result;
  for (std::size_t i = 0; i < n; ++i)
    result.push_back (
        { photos[i],
          { double (i % columns) / columns, double (i / columns) / rows,
            1. / columns, 1. / rows } });
  return result;
}

sheet
capture (catalog_store &store, layout plan, std::stop_token stop)
{
  check_canceled (stop);
  const auto filled = _filled (plan);
  if (filled.empty ())
    throw std::invalid_argument (_ ("select photos to print"));
  const auto geometry = measure (plan.setup);
  sheet result{ std::move (plan), {}, {}, {} };
  original_bindings originals;
  if (!result.plan.style.empty ())
    {
      auto &style
          = result.style.emplace (load_style (store, result.plan.style));
      for (auto &[id, file] : style.resources.originals)
        {
          auto binding = resolve_source (store, id);
          if (auto *source = std::get_if<resolved_source> (&binding))
            file = source->source;
          originals.emplace (id, file);
        }
    }
  result.title = _title (store, *result.plan.boxes[filled.front ()].version);
  for (const auto i : filled)
    {
      const auto &item = result.plan.boxes[i];
      check_canceled (stop);
      physical (geometry, item.area);
      const auto &v = *item.version;
      if (!v.head)
        throw std::invalid_argument (_ ("version has no saved edit"));
      const auto version = find_version (store, v.id);
      if (!version || version->source != v.source || version->head != v.head)
        throw std::invalid_argument (
            _ ("photo changed - refresh print layout"));
      if (result.photos.contains (v.id))
        continue;
      auto photo = load_revision (store, *v.head, originals);
      if (result.style)
        {
          const auto style = checked (
              resolve_style (store, v.id, photo.root, *result.style,
                             result.plan.append ? paste_mode::append
                                                : paste_mode::overwrite));
          edit root = *photo.root;
          if (!result.plan.append)
            {
              const auto &file = photo.resources.originals.at (root.source);
              if (!file)
                throw std::invalid_argument (
                    _ ("original is offline or has changed"));
              const auto fresh
                  = initial_edit (decode_original (root, photo.resources));
              root.stack = fresh->stack;
              root.masks.clear ();
            }
          const auto styled = checked (
              result.plan.append
                  ? append_fragment (std::move (root), style.fragment)
                  : overwrite_operations (std::move (root), photo.root,
                                          style.fragment));
          auto &r = photo.resources;
          r.originals.insert (style.resources.originals.begin (),
                              style.resources.originals.end ());
          r.assets.insert (style.resources.assets.begin (),
                           style.resources.assets.end ());
          r.revisions.insert (style.resources.revisions.begin (),
                              style.resources.revisions.end ());
          photo = resolve_authored (styled, r);
        }
      if (uses_variables (*photo.root))
        result.variables.emplace (v.id,
                                  std::make_shared<const output_variables> (
                                      capture_output_variables (store, v.id)));
      result.photos.emplace (v.id, std::move (photo));
    }
  return result;
}

std::vector<preview>
proof (const sheet &images, const bound_target &monitor, int edge,
       render_dispatch &engine, std::stop_token stop)
{
  if (edge < 1)
    throw std::invalid_argument ("invalid preview size");
  const auto page = measure (images.plan.setup);
  const auto density = std::min (images.plan.setup.dpi / mm_per_inch,
                                 edge / std::max (page.width, page.height));
  const auto &color = images.plan.color;
  std::vector<preview> result;
  for (const auto i : _filled (images.plan))
    {
      auto tile
          = _render (images, images.plan.boxes[i], density, engine, stop);
      auto frame = print_proof (*tile.request, tile.pixels, color, monitor);
      result.push_back (
          { i, tile.position, std::move (frame), tile.original,
            color.printer
                && printer_exceeds (tile.request->delivery, *color.printer) });
    }
  check_canceled (stop);
  return result;
}

bool
pdf_available ()
{
#ifdef DT_PRINT_PDF
  return true;
#else
  return false;
#endif
}

pinned_asset
document (const sheet &images, render_dispatch &engine, std::stop_token stop)
{
  check_canceled (stop);
#ifdef DT_PRINT_PDF
  constexpr double pt = 72. / mm_per_inch;
  const auto geometry = measure (images.plan.setup);
  const auto boxes = _filled (images.plan);
  const auto points = [] (rect r)
    { return pdf_rect{ r.x * pt, r.y * pt, r.width * pt, r.height * pt }; };
  const auto close = [] (FILE *f) { std::fclose (f); };
  const std::unique_ptr<FILE, decltype (close)> file (std::tmpfile (), close);
  if (!file)
    throw std::runtime_error (_ ("cannot create print document"));
  const int fd = fileno (file.get ());
  write_pdf_sheet (
      fd, geometry.width * pt, geometry.height * pt, boxes.size (),
      [&] (std::size_t i)
        {
          auto photo
              = _render (images, images.plan.boxes[boxes[i]],
                         images.plan.setup.dpi / mm_per_inch, engine, stop);
          // on Linux, ICCBased data may be converted again by the print
          // filter. use device values only with explicit application-managed
          // color
          return pdf_photo{ std::move (photo.pixels),
                            points (photo.position.image),
                            points (photo.position.clip),
                            images.plan.color.printer.has_value () };
        },
      stop);
  check_canceled (stop);
  auto bytes = pinned_asset::read ("/proc/self/fd/" + std::to_string (fd));
  if (!bytes)
    throw std::runtime_error (_ ("cannot read print document"));
  return std::move (*bytes);
#else
  (void)images;
  (void)engine;
  throw std::invalid_argument (_ ("PDF printing is unavailable"));
#endif
}
}
