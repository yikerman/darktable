/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/thumbnail.h"
#include "catalog/variables.hpp"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "runtime/spatial.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
static bool
_edited (thumbnail_kind kind)
{
  return kind == thumbnail_kind::edited
         || kind == thumbnail_kind::edited_with_scope;
}

thumbnail_ticket
capture_thumbnail (catalog_store &store, const browse_page &page,
                   std::size_t index, thumbnail_kind kind, int extent,
                   bound_target monitor, bool detect,
                   interpolation_filters filters)
{
  if (extent <= 0 || monitor.model != color_model::rgb)
    throw std::invalid_argument ("invalid thumbnail target");
  const auto &row = page.rows.at (index);
  const auto version = find_version (store, row.id);
  if (!version || row.source != version->source || row.head != version->head)
    throw std::invalid_argument ("stale thumbnail row");
  thumbnail_request request{ page.cell (index),   *version, kind, extent,
                             std::move (monitor), {},       {} };
  request.detect = detect;
  request.filters = filters;
  if (row.head && _edited (kind))
    {
      auto revision = load_revision (store, *row.head);
      request.root = revision.root;
      if (uses_variables (*revision.root))
        request.variables = std::make_shared<const output_variables> (
            capture_output_variables (store, row.id));
      request.resources = std::move (revision.resources);
    }
  else
    {
      auto file = resolve_source (store, row.source);
      if (auto *found = std::get_if<resolved_source> (&file))
        request.resources.originals.emplace (row.source,
                                             std::move (found->source));
    }
  const auto &sources = request.resources.originals;
  if (!sources.contains (row.source) || !sources.at (row.source))
    throw std::invalid_argument ("missing thumbnail original");
  return std::make_shared<const thumbnail_request> (std::move (request));
}

// camera focus belongs to the scene before edits. A blur or sharpen
// changes the displayed peaking but must not move the detected subject
static std::vector<focus_region>
_regions (const decoded_image &input, const pinned_source &source,
          const edit &root, const render_options &options)
{
  const auto preview = embedded_preview (source, input.facts);
  if (!preview)
    return {};
  auto regions = detect_focus (preview->rgb (), false);
  // the embedded preview is already oriented by the camera decoder
  const auto first = first_rgb (root);
  if (regions.empty () || first == root.stack.size ())
    return regions;
  const edit_projection project (root, root.stack[first].id,
                                 photo_frame (input), options);
  const auto bounds = options.region;
  const auto map = [&] (double x, double y)
    {
      const auto p = project.forward (mask_point{ float (x), float (y) });
      return pixel_point{ (p.x + .5 - bounds.x) / bounds.width,
                          (p.y + .5 - bounds.y) / bounds.height };
    };
  for (auto &region : regions)
    {
      const auto p = map (region.x, region.y);
      const auto u = map (region.x + region.rx, region.y);
      const auto v = map (region.x, region.y + region.ry);
      region.x = p.x;
      region.y = p.y;
      region.rx = std::hypot (u.x - p.x, v.x - p.x);
      region.ry = std::hypot (u.y - p.y, v.y - p.y);
    }
  return regions;
}

thumbnail_result
render_thumbnail (thumbnail_ticket ticket, std::stop_token stop,
                  std::shared_ptr<render_dispatch> execution)
{
  check_canceled (stop);
  const auto &resources = ticket->resources;
  const auto &source = *resources.originals.at (ticket->version.source);
  // the camera's own picture is no original of the edit
  const bool embedded = ticket->kind == thumbnail_kind::camera;
  const auto decoded
      = embedded       ? decode_source (source, decode_quality::camera_preview)
        : ticket->root ? decode_original (**ticket->root, resources)
                       : decode_source (source);
  check_canceled (stop);
  const auto root = ticket->root ? *ticket->root : initial_edit (decoded);
  const auto full = photo_bounds (*root, decoded);
  const auto scale = std::min (ticket->kind == thumbnail_kind::proxy ? .5 : 1.,
                               double (ticket->extent)
                                   / std::max (full.width, full.height));
  render_options options{ full };
  options.filters = ticket->filters;
  if (ticket->variables)
    {
      auto v = *ticket->variables;
      v.crop = { full.width, full.height };
      options.variables
          = std::make_shared<const output_variables> (std::move (v));
    }
  options.purpose = render_purpose::thumbnail;
  options.scope = ticket->kind == thumbnail_kind::edited_with_scope;
  if (!_edited (ticket->kind))
    options.quality = render_quality::proxy;
  options.grid.scale = scale;
  options.region = photo_bounds (*root, decoded, options);
  options.display = display_targets{ ticket->monitor, {} };
  const auto request = capture_request (root, ticket->resources, options);

  if (!execution)
    execution = std::make_shared<render_dispatch> ();
  evaluated_image image
      = embedded ? evaluated_image{ on_host (
                                        [&] (device_chain &chain)
                                          {
                                            return transport (
                                                       chain, decoded.rgb (),
                                                       grid_map (full, 1,
                                                                 options.grid),
                                                       options.filters.scaling)
                                                .value ();
                                          }),
                                    {} }
                 : execution->render (request, decoded, stop);
  check_canceled (stop);
  auto frame = make_frame (*request, image);
  std::vector<focus_region> regions;
  if (ticket->detect)
    {
      check_canceled (stop);
      regions = _regions (decoded, source, *root, options);
      check_canceled (stop);
    }
  return { std::move (ticket), std::move (frame), full, std::move (regions) };
}

bool
current_thumbnail (const browse_session &session,
                   const thumbnail_ticket &binding,
                   const thumbnail_result &reply)
{
  return binding && binding == reply.ticket && session.current (binding->cell);
}
}
