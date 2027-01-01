/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/pinned_export.h"

#include <ranges>
#include <stdexcept>

namespace dt
{
pinned_export
pin_export (edit_session::snapshot root, const revision_resources &available,
            render_options options, export_output output,
            std::optional<bound_target> replacement)
{
  const auto name = output.path.filename ();
  if (name.empty () || name == "." || name == ".."
      || output.path.native ().find ('\0') != std::string::npos)
    throw std::invalid_argument ("missing or invalid export filename");
  output.path = std::filesystem::absolute (output.path);
  request_ptr request;
  const pinned_source *original;
  if (output.format == export_format::copy)
    {
      if (options.plane || options.all_masks)
        throw std::invalid_argument ("invalid mask layer selection");
      const auto source = available.originals.find (root->source);
      if (source == available.originals.end () || !source->second
          || source->second->id () != root->source)
        throw std::invalid_argument ("original is offline or has changed");
      original = &*source->second;
    }
  else
    {
      options.purpose = render_purpose::export_file;
      request = capture_request (root, available, std::move (options),
                                 std::move (replacement));
      original = &request->original ();
    }
  // an offline layer can return before publication and must still be protected
  const auto &originals
      = request ? request->closure.resources.originals : available.originals;
  return { .request = std::move (request),
           .output = std::move (output),
           .original = *original,
           .originals = { std::from_range, std::views::keys (originals) } };
}
}
