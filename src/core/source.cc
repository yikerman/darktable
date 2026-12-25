/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/source.h"

#include <glib.h>
#include <utility>

namespace dt
{
template <typename Id>
pinned_bytes<Id>::pinned_bytes (std::shared_ptr<const std::uint8_t[]> storage,
                                std::size_t length)
    : data (std::move (storage)), size (length)
{
  GChecksum *sum = g_checksum_new (G_CHECKSUM_SHA256);
  if (size)
    g_checksum_update (sum, data.get (), size);
  gsize n = identity.bytes.size ();
  g_checksum_get_digest (sum, identity.bytes.data (), &n);
  g_checksum_free (sum);
}

template <typename Id>
pinned_bytes<Id>::pinned_bytes (std::span<const std::uint8_t> bytes)
    : pinned_bytes ({ static_cast<std::uint8_t *> (
                          g_memdup2 (bytes.data (), bytes.size ())),
                      g_free },
                    bytes.size ())
{
}

template <typename Id>
std::optional<pinned_bytes<Id>>
pinned_bytes<Id>::read (const std::filesystem::path &path)
{
  gchar *contents;
  gsize length;
  if (!g_file_get_contents (path.c_str (), &contents, &length, nullptr))
    return std::nullopt;
  return pinned_bytes ({ reinterpret_cast<std::uint8_t *> (contents), g_free },
                       length);
}

template class pinned_bytes<source_id>;
template class pinned_bytes<asset_id>;

std::variant<resolved_source, source_error>
resolve_source (source_id expected, const std::filesystem::path &original,
                const std::filesystem::path &offline_copy)
{
  auto error = source_error::unavailable;
  for (bool offline : { false, true })
    {
      const auto &path = offline ? offline_copy : original;
      if (path.empty ())
        continue;
      if (auto candidate = pinned_source::read (path))
        {
          if (candidate->id () == expected)
            return resolved_source{ std::move (*candidate), offline };
          error = source_error::changed;
        }
    }
  return error;
}
}
