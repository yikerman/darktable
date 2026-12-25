/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/identity.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <variant>

namespace dt
{
// only the frozen bytes are authoritative. neither an open descriptor nor
// a private file mapping protects a queued render against in-place writes
template <typename Id> class pinned_bytes
{
public:
  explicit pinned_bytes (std::span<const std::uint8_t> bytes);
  static std::optional<pinned_bytes> read (const std::filesystem::path &path);

  Id
  id () const
  {
    return identity;
  }
  std::span<const std::uint8_t>
  bytes () const
  {
    return { data.get (), size };
  }
  bool
  operator== (const pinned_bytes &other) const
  {
    return identity == other.identity;
  }

private:
  pinned_bytes (std::shared_ptr<const std::uint8_t[]> data, std::size_t size);

  std::shared_ptr<const std::uint8_t[]> data;
  std::size_t size;
  Id identity;
};

using pinned_source = pinned_bytes<source_id>;
using pinned_asset = pinned_bytes<asset_id>;

struct resolved_source
{
  pinned_source source;
  bool offline;
};

enum class source_error
{
  unavailable,
  changed
};

std::variant<resolved_source, source_error>
resolve_source (source_id expected, const std::filesystem::path &original,
                const std::filesystem::path &offline_copy = {});
}
