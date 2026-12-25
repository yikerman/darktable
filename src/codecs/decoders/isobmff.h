/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/decoders/decoder.h"
#include <stdexcept>

namespace dt
{
// irot counts counterclockwise quarter turns. imir is applied after rotation.
// rows are no mirror, vertical mirror, horizontal mirror (common/image.h:676)
inline int
item_orientation (unsigned rotations, int mirror)
{
  static constexpr int exif[][4]{ { 1, 8, 3, 6 },
                                  { 4, 5, 2, 7 },
                                  { 2, 7, 4, 5 } };
  if (rotations > 3 || mirror < -1 || mirror > 1)
    throw std::invalid_argument ("invalid image transform");
  return exif[mirror + 1][rotations];
}

// the four-byte big-endian offset is relative to the end of the field
inline void
read_item_exif (input_facts &facts, encoded_bytes box)
{
  if (box.size () < 4)
    throw std::invalid_argument ("truncated EXIF box");
  const auto offset = (std::uint32_t (box[0]) << 24) | (box[1] << 16)
                      | (box[2] << 8) | box[3];
  if (offset > box.size () - 4)
    throw std::invalid_argument ("invalid EXIF offset");
  read_exif (facts, box.subspan (4 + std::size_t (offset)));
}

inline void
read_nclx (input_facts &facts, int primaries, int transfer)
{
  if (primaries == 2 && transfer == 2)
    return;
  try
    {
      facts.cicp = input_cicp (primaries, transfer);
    }
  catch (const std::invalid_argument &)
    {
      // an ICC profile is authoritative even when NCLX cannot describe it
      if (!facts.embedded_profile)
        throw;
    }
}
}
