/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"
#include "runtime/photo.h"
#include "session/render_view.h"

namespace dt::cases
{
inline std::shared_ptr<const render_frame>
preview_frame (const render_request &request, const decoded_image &original,
               const evaluated_image &pixels,
               const memory_budget &budget = memory_budget (1 << 20))
{
  auto result = make_frame (request, pixels);
  result.projection
      = prepare_projection (request, original, [&] (std::size_t bytes)
                              { return budget.reserve (bytes); });
  return std::make_shared<const render_frame> (std::move (result));
}

inline std::shared_ptr<const view_frame>
preview_view (const request_ptr &request, const decoded_image &original)
{
  auto frame
      = preview_frame (*request, original, evaluate_photo (request, original));
  return std::make_shared<const view_frame> (request_id{}, request,
                                             std::move (frame));
}
}
