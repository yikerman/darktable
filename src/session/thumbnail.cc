/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/thumbnail.h"
#include "codecs/input.h"
#include "runtime/photo.h"
#include "runtime/spatial.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
thumbnail_ticket
capture_thumbnail (catalog_store &store, const browse_page &page,
                   std::size_t index, thumbnail_kind kind, int extent,
                   bound_target monitor)
{
  if (extent <= 0 || monitor.model != color_model::rgb)
    throw std::invalid_argument ("invalid thumbnail target");
  const auto &row = page.rows.at (index);
  const auto version = find_version (store, row.id);
  if (!version || row.source != version->source || row.head != version->head)
    throw std::invalid_argument ("stale thumbnail row");
  thumbnail_request request{ page.cell (index),   *version, kind, extent,
                             std::move (monitor), {},       {} };
  if (row.head && kind == thumbnail_kind::edited)
    {
      auto revision = load_revision (store, *row.head);
      request.root = revision.root;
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
  options.purpose = render_purpose::thumbnail;
  if (ticket->kind != thumbnail_kind::edited)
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
                                                                 options.grid))
                                                .value ();
                                          }),
                                    {} }
                 : execution->render (request, decoded, stop);
  check_canceled (stop);
  return { std::move (ticket), make_frame (*request, image) };
}

bool
current_thumbnail (const browse_session &session,
                   const thumbnail_ticket &binding,
                   const thumbnail_result &reply)
{
  return binding && binding == reply.ticket && session.current (binding->cell);
}
}
