/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/identity.h"

#include <concepts>
#include <string_view>

using namespace dt;

static_assert (!std::equality_comparable_with<source_id, asset_id>);
static_assert (!std::equality_comparable_with<version_id, revision_id>);
static_assert (!std::equality_comparable_with<instance_id, mask_id>);
static_assert (!std::convertible_to<std::size_t, instance_id>);
static_assert (!std::convertible_to<std::size_t, asset_id>);
static_assert (!std::convertible_to<view_id, session_id>);

int
main ()
{
  struct original
  {
    std::string_view path;
    source_id content;
  };
  struct version
  {
    version_id id;
    source_id source;
    revision_id head;
  };

  original file{ "A.raw", source_id{ { 1 } } };
  version a{ version_id{ 1 }, file.content, revision_id{ 10 } };
  const version b{ version_id{ 2 }, file.content, revision_id{ 11 } };
  if (a.id == b.id || a.source != b.source)
    return 1;

  file.path = "renamed.raw";
  if (file.content != a.source)
    return 2;
  file.content.bytes.back () = 1;
  if (file.content == a.source || file.content == b.source)
    return 3;

  const auto saved = a;
  a.head = revision_id{ 12 };
  if (a.id != saved.id || a.head == saved.head)
    return 4;

  const request_id pending{ session_id{ 1 }, view_id{ 1 }, 1 };
  const request_id proof{ pending.session, view_id{ 2 }, 1 };
  const request_id next{ pending.session, pending.view, 2 };
  const request_id reopened{ session_id{ 2 }, pending.view, 1 };
  if (pending == proof || pending == next || pending == reopened)
    return 5;
}
