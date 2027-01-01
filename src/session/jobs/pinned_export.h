/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/export_output.h"
#include "core/work_queue.h"
#include "ir/request.h"
#include "session/edit_session.h"

#include <set>
#include <utility>

namespace dt
{
class render_dispatch;

struct pinned_export
{
  request_ptr request; // empty for a byte copy
  export_output output;
  std::shared_ptr<render_dispatch> execution{};
  pinned_source original;
  std::set<source_id> originals;
};

pinned_export pin_export (edit_session::snapshot root,
                          const revision_resources &available,
                          render_options options, export_output output,
                          std::optional<bound_target> replacement = {});

[[nodiscard]] auto
submit_export (work_queue &queue, pinned_export input, auto deliver)
{
  return queue.submit (
      [input = std::move (input),
       deliver = std::move (deliver)] (std::stop_token stop)
        {
          check_canceled (stop);
          // only the destination knows when cancellation gives way to
          // publication
          return deliver (input, stop);
        });
}
}
