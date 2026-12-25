/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/pinned_export.h"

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
  options.purpose = render_purpose::export_file;
  return { capture_request (std::move (root), available, std::move (options),
                            std::move (replacement)),
           std::move (output) };
}
}
