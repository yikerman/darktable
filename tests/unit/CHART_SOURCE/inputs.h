/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <bit>
#include <filesystem>
#include <fstream>

namespace dt::cases
{
inline void
chart_pfm (const std::filesystem::path &path, std::array<float, 3> color)
{
  std::ofstream file (path, std::ios::binary);
  file << "PF\n20 20\n"
       << (std::endian::native == std::endian::little ? -1 : 1) << ".0\n";
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 20; ++x)
      for (float component : color)
        {
          const auto bytes = std::bit_cast<std::array<char, 4>> (
              x < 2 || y < 2 || x >= 18 || y >= 18 ? 0.f : component);
          file.write (bytes.data (), bytes.size ());
        }
}

inline void
chart_layout (const std::filesystem::path &path)
{
  std::ofstream (path) << "BOXES 1\nY 1 1 A A 20 20 0 0 0 0\n\nBOX_SHRINK 1\n";
}
}
