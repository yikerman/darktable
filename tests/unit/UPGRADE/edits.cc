/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/UPGRADE/edits.h"
#include "ir/edit_codec.h"
#include "tests/unit/UPGRADE/sample.h"

#include <algorithm>
#include <cstdio>

using namespace dt;
namespace fs = std::filesystem;

static bool
_explained (std::span<const std::uint8_t> bytes, std::string_view reason)
{
  try
    {
      decode_edit (bytes);
    }
  catch (const std::invalid_argument &e)
    {
      return std::string_view (e.what ()).find (reason)
             != std::string_view::npos;
    }
  return false;
}

// the application's own operations and built-in settings, as stored by each
// build. a new encoding needs its files: run this program with their directory
int
main (int argc, char **argv)
{
  // photo-2.edit has the same values as photo.edit, saved after crop became a
  // registered operation
  const std::pair<const char *, edit> authored[]{
    { "photo.edit", cases::authored_photo () },
    { "photo-2.edit", cases::authored_photo () },
    { "sensor.edit", cases::authored_sensor () },
    { "operations.edit", cases::authored_operations () }
  };
  if (argc == 2)
    {
      for (const auto &[name, image] : authored)
        cases::write_bytes (fs::path (argv[1]) / name, encode_edit (image));
      return 0;
    }

  for (std::uint32_t encoding = 1; encoding <= edit_encoding; ++encoding)
    {
      const auto dir
          = fs::path (DT_FIXTURES) / ("encoding-" + std::to_string (encoding));
      for (const auto &[name, image] : authored)
        {
          const bool former_crop
              = encoding <= 2 && std::string_view (name) == "photo.edit";
          if (encoding == 1 && std::string_view (name) == "photo-2.edit")
            continue;
          const auto stored = cases::read_bytes (dir / name);
          const auto decoded = decode_edit (stored);
          const auto saved = encode_edit (decoded);
          if (decode_edit (saved) != decoded)
            return 1;

          auto expected = image;
          bool current = encoding == edit_encoding && !former_crop;
          for (std::size_t i = 0; i < expected.stack.size (); ++i)
            if (const auto *local
                = std::get_if<operation_values> (&expected.stack[i].params))
              if (operation (local->name).version () > 1)
                {
                  // the operation's own test knows what its steps make of
                  // these fields
                  expected.stack[i].params = decoded.stack.at (i).params;
                  current = false;
                }
          if (decoded != expected)
            {
              std::fprintf (stderr, "%s of encoding %u changed\n", name,
                            encoding);
              return 2;
            }
          // any change to the layout must come with a new encoding
          if (current && saved != stored)
            return 3;
        }
    }

  const auto bytes = cases::read_bytes (fs::path (DT_FIXTURES)
                                        / "encoding-2/operations.edit");
  const auto after = [&] (std::string_view tag)
    {
      const auto found = std::ranges::search (bytes, tag);
      return found.end () - bytes.begin () + 1;
    };
  auto changed = bytes;
  changed.at (after ("version")) = edit_encoding + 1;
  if (!_explained (changed, "newer version"))
    return 4;
  for (std::uint8_t absent : { 0, 1 })
    {
      changed.at (after ("version")) = absent;
      if (!_explained (changed, "invalid"))
        return 5;
    }
  changed = bytes;
  changed.at (after ("velvia") - 1) = 200;
  if (!_explained (changed, "velvia settings were saved by a newer version"))
    return 6;
  changed.at (after ("velvia") - 1) = 0;
  if (!_explained (changed, "invalid"))
    return 7;
  changed = bytes;
  changed.at (after ("velvia") - 2) = 'o';
  if (!_explained (changed, "unknown image operation: velvio"))
    return 8;

  // saved when colisa, tonemap and vibrance existed. the edit is refused as a
  // whole, and the reason names one
  if (!_explained (cases::read_bytes (fs::path (DT_FIXTURES)
                                      / "encoding-2/retired.edit"),
                   "unknown image operation: colisa"))
    return 9;
}
