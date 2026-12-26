/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// saved edits, fragments, settings and colors: refused, or read and written
// the same

#include "ir/edit_codec.h"
#include "tests/fuzz/fuzz.hpp"

#include <optional>
#include <stdexcept>

using namespace dt;

static void
_same (std::span<const std::uint8_t> bytes, auto decode, auto encode)
{
  std::optional<decltype (decode (bytes))> value;
  try
    {
      value = decode (bytes);
    }
  catch (const std::invalid_argument &)
    {
      return;
    }
  // the operations here have only one version
  const auto again = encode (*value);
  require (std::ranges::equal (again, bytes));
}

void
fuzz (std::span<const std::uint8_t> bytes)
{
  _same (bytes, decode_edit, encode_edit);
  _same (bytes, decode_settings, encode_settings);
  _same (bytes, decode_colors, encode_colors);
  // the document of a fragment is not kept
  try
    {
      const auto parts = decode_fragment (bytes);
      require (*decode_fragment (encode_fragment (parts)) == *parts);
    }
  catch (const std::invalid_argument &)
    {
    }
}
