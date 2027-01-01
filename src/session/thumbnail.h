/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"
#include "catalog/revision.h"
#include "core/work_queue.h"
#include "runtime/dispatch.h"
#include "runtime/focus.h"
#include "runtime/frame_output.h"

namespace dt
{
enum class thumbnail_kind
{
  camera,
  proxy,
  edited,
  edited_with_scope
};

struct thumbnail_request
{
  browse_cell cell;
  version_info version;
  thumbnail_kind kind;
  int extent;
  bound_target monitor;
  std::optional<valid_edit> root; // null for the default edit
  revision_resources resources;
  bool detect = false;
  interpolation_filters filters{};
  std::shared_ptr<const output_variables> variables{};
};

using thumbnail_ticket = std::shared_ptr<const thumbnail_request>;
struct thumbnail_result
{
  thumbnail_ticket ticket;
  render_frame frame;
  pixel_rect full; // edited bounds before the thumbnail grid rounds outward
  std::vector<focus_region> regions{};
};

thumbnail_ticket capture_thumbnail (catalog_store &store,
                                    const browse_page &page, std::size_t index,
                                    thumbnail_kind kind, int extent,
                                    bound_target monitor, bool detect = false,
                                    interpolation_filters filters = {});
thumbnail_result
render_thumbnail (thumbnail_ticket ticket, std::stop_token stop = {},
                  std::shared_ptr<render_dispatch> execution = {});
bool current_thumbnail (const browse_session &session,
                        const thumbnail_ticket &binding,
                        const thumbnail_result &reply);
}
