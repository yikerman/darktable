/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "tests/fuzz/fuzz.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>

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
  const auto again = encode (*value);
  if (std::ranges::equal (again, bytes))
    return;

  // only an older encoding may change on save, and only once
  const auto version = [] (std::span<const std::uint8_t> data)
    {
      const auto tag
          = std::ranges::search (data, std::string_view ("version"));
      const auto offset = tag.end () - data.begin () + 1;
      require (offset + sizeof (edit_encoding) <= data.size ());
      return data.subspan (offset, sizeof (edit_encoding));
    };
  require (!std::ranges::equal (version (bytes), version (again)));
  const auto upgraded = decode (again);
  if constexpr (std::is_same_v<decltype (upgraded), const valid_edit>)
    require (*upgraded == **value);
  require (encode (upgraded) == again);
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
