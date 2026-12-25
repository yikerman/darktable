/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_store.h"
#include "core/identity.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dt
{
enum class handoff_status
{
  unknown,
  delivered,
  undelivered
};

// key identifies a single intended effect. item holds the immutable submission
// bytes, or a content reference the destination can verify before use.
struct handoff_request
{
  std::string key, destination;
  std::vector<std::uint8_t> item;
  std::optional<revision_id> revision{};
  bool operator== (const handoff_request &) const = default;
};

struct handoff_record
{
  handoff_request request;
  handoff_status status;
  bool deduplicated;
  std::uint64_t attempt;
};

std::optional<handoff_record> find_handoff (catalog_store &store,
                                            std::string_view key);
std::vector<handoff_record> unresolved_handoffs (catalog_store &store);

// only authoritative evidence for this exact request can permit another
// submission
handoff_status confirm_handoff (catalog_store &store,
                                const handoff_record &observed,
                                handoff_status status);

namespace catalog_detail
{
// only the caller that received a newly committed attempt may submit it
struct handoff_claim
{
  handoff_record record;
  bool submit;
};

handoff_claim claim_handoff (catalog_store &store,
                             const handoff_request &request, bool deduplicates,
                             bool retry);
}
}
