/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <span>
#include <string_view>

// each target defines it. an exception that it lets pass is a finding
void fuzz (std::span<const std::uint8_t> bytes);

namespace dt
{
inline void
require (bool holds,
         std::source_location at = std::source_location::current ())
{
  if (holds)
    return;
  std::fprintf (stderr, "%s:%u: a law does not hold\n", at.file_name (),
                at.line ());
  std::abort ();
}

// the first byte chooses, so that one target serves several readers
inline unsigned
choose (std::span<const std::uint8_t> &bytes, unsigned count)
{
  if (bytes.empty ())
    return 0;
  const auto first = bytes.front ();
  bytes = bytes.subspan (1);
  return first % count;
}

inline std::string_view
text (std::span<const std::uint8_t> bytes)
{
  return { reinterpret_cast<const char *> (bytes.data ()), bytes.size () };
}
}

extern "C" int
LLVMFuzzerTestOneInput (const std::uint8_t *data, std::size_t size)
{
  fuzz ({ data, size });
  return 0;
}
