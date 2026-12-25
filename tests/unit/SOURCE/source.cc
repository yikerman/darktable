/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/source.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <string_view>

using namespace dt;
namespace fs = std::filesystem;

struct files
{
  fs::path root;
  ~files () { fs::remove_all (root); }
};

int
main ()
{
  char name[] = "source-XXXXXX";
  if (!mkdtemp (name))
    return 1;
  const files temp{ name };
  const auto original = temp.root / "original";
  const auto backup = temp.root / "backup";
  const auto profile = temp.root / "profile.icc";
  constexpr source_id abc{
    { 0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
      0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
      0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad }
  };
  std::ofstream (original) << "abc";
  auto pending = resolve_source (abc, original, backup);
  if (std::get<resolved_source> (pending).offline)
    return 2;
  const auto queued = std::get<resolved_source> (pending).source;

  fs::rename (original, backup);
  if (std::get<source_error> (resolve_source (abc, original))
      != source_error::unavailable)
    return 3;
  pending = resolve_source (abc, original, backup);
  if (!std::get<resolved_source> (pending).offline)
    return 4;

  std::ofstream (original) << "xyz";
  if (std::get<source_error> (resolve_source (abc, original))
      != source_error::changed)
    return 5;
  if (!std::get<resolved_source> (resolve_source (abc, original, backup))
           .offline)
    return 6;
  std::ofstream (backup) << "xyz";
  if (std::get<source_error> (resolve_source (abc, original, backup))
      != source_error::changed)
    return 7;
  if (queued.id () != abc
      || !std::ranges::equal (queued.bytes (), std::string_view ("abc")))
    return 8;

  std::array<std::uint8_t, 3> payload{ 1, 0, 2 };
  const pinned_asset owned (payload);
  std::ofstream (profile).write ("\1\0\2", 3);
  const auto first = pinned_asset::read (profile);
  if (!first || first->id () != owned.id ())
    return 9;
  payload.back () = 3;
  std::ofstream (profile).write ("\1\0\3", 3);
  const auto second = pinned_asset::read (profile);
  if (!second || first->id () == second->id ()
      || second->id () != pinned_asset (payload).id ())
    return 10;
  if (!std::ranges::equal (first->bytes (), owned.bytes ())
      || owned.bytes ()[2] != 2)
    return 11;
  fs::remove (profile);
  if (pinned_asset::read (profile))
    return 12;
}
