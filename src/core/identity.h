/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <compare>
#include <cstdint>

namespace dt
{
// SHA-256 of the original bytes or owned payload, independent of its location
struct source_id
{
  std::array<std::uint8_t, 32> bytes;
  auto operator<=> (const source_id &) const = default;
};

struct asset_id
{
  std::array<std::uint8_t, 32> bytes;
  auto operator<=> (const asset_id &) const = default;
};

// catalog-local identities survive reopening. a version can select a different
// revision, but a revision always names the same immutable edit
struct version_id
{
  std::int64_t value;
  auto operator<=> (const version_id &) const = default;
};

struct revision_id
{
  std::int64_t value;
  auto operator<=> (const revision_id &) const = default;
};

// stable within an edit lineage across reordering and undo. duplicates get
// fresh IDs
struct instance_id
{
  std::int64_t value;
  auto operator<=> (const instance_id &) const = default;
};

struct mask_id
{
  std::int64_t value;
  auto operator<=> (const mask_id &) const = default;
};

// each open gets a fresh process-local session, even for the same version
struct session_id
{
  std::uint64_t value;
  auto operator<=> (const session_id &) const = default;
};

struct view_id
{
  std::uint64_t value;
  auto operator<=> (const view_id &) const = default;
};

// a view is unique within its session. only the current request can publish
// to that view, even when an earlier request computed identical pixels
struct request_id
{
  session_id session;
  view_id view;
  std::uint64_t sequence;
  bool operator== (const request_id &) const = default;
};
}
