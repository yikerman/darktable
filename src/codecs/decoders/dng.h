/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/decoders/decoder.h"
#include <bit>
#include <cmath>
#include <stdexcept>

namespace dt
{
// DNG 1.7.1, OpcodeList3. integers and floats use network byte order
// regardless of the byte order of the surrounding TIFF
inline void
read_post_gain (input_facts &facts, encoded_bytes bytes,
                const decode_admission &admit)
{
  auto take = [] (encoded_bytes &src, std::size_t n)
    {
      if (n > src.size ())
        throw std::invalid_argument ("truncated DNG opcode list");
      auto out = src.first (n);
      src = src.subspan (n);
      return out;
    };
  const auto integer = [&] (encoded_bytes &src)
    {
      const auto b = take (src, 4);
      return (std::uint32_t (b[0]) << 24) | (std::uint32_t (b[1]) << 16)
             | (b[2] << 8) | b[3];
    };
  const auto number = [&] (encoded_bytes &src)
    {
      const std::uint64_t high = integer (src);
      return std::bit_cast<double> ((high << 32) | integer (src));
    };
  const auto n = integer (bytes);
  const unsigned colors = facts.kind () == input_kind::monochrome ? 1
                          : facts.fourth                          ? 4
                                                                  : 3;
  for (unsigned i = 0; i < n; ++i)
    {
      const auto code = integer (bytes);
      integer (bytes);
      const auto flags = integer (bytes);
      const auto size = integer (bytes);
      auto op = take (bytes, size);
      // a lens instance can be disabled or removed. it cannot fulfill a
      // mandatory correction, even for an opcode that it recognizes
      if ((flags & 1) && (code == 1 || code == 3))
        {
          if (!std::holds_alternative<dng_lens> (facts.correction))
            facts.correction.emplace<dng_lens> ();
          auto &lens = std::get<dng_lens> (facts.correction);
          const auto coefficient = [&]
            {
              const float v = number (op);
              if (!std::isfinite (v) || std::abs (v) > 1e6f)
                throw std::invalid_argument ("invalid DNG lens coefficient");
              return v;
            };
          if (code == 1)
            {
              const auto planes = integer (op);
              if ((planes != 1 && planes != 3)
                  || op.size () != (6 * planes + 2) * 8)
                throw std::invalid_argument ("invalid DNG rectilinear warp");
              lens.warp.resize (planes);
              for (auto &plane : lens.warp)
                {
                  for (auto &v : plane)
                    v = coefficient ();
                  take (op, 16); // tangential terms
                }
            }
          else
            {
              if (op.size () != 7 * 8)
                throw std::invalid_argument ("invalid DNG radial vignette");
              for (auto &v : lens.vignette.emplace ())
                v = coefficient ();
            }
          continue;
        }
      if (code != 9)
        {
          if (flags & 1)
            continue;
          throw std::invalid_argument (
              "unsupported required DNG opcode after demosaic");
        }
      const auto top = integer (op), left = integer (op),
                 bottom = integer (op), right = integer (op);
      const auto plane = integer (op), planes = integer (op),
                 rows = integer (op), columns = integer (op);
      const auto height = integer (op), width = integer (op);
      const auto dy = number (op), dx = number (op), y = number (op),
                 x = number (op);
      const auto channels = integer (op);
      if (facts.post_gain || top || left
          || bottom != unsigned (facts.active.height)
          || right != unsigned (facts.active.width) || plane != 0
          || planes != colors || rows != 1 || columns != 1 || width < 2
          || height < 2 || (channels != 1 && (channels != 3 || colors != 3))
          || width > op.size () / 4 / channels / height
          || op.size () != std::size_t (width) * height * channels * 4
          || !(std::isfinite (float (x)) && std::isfinite (float (y)) && dx > 0
               && dy > 0 && std::isfinite (float (dx))
               && std::isfinite (float (dy)) && std::isfinite (float (1 / dx))
               && std::isfinite (float (1 / dy))))
        throw std::invalid_argument ("unsupported DNG post-demosaic gain map");
      if (admit)
        admit (op.size ());
      auto map = std::make_shared<gain_map> (
          int (width), int (height), int (channels), float (x), float (y),
          float (1 / dx), float (1 / dy), std::vector<float> (op.size () / 4));
      for (auto &weight : map->values)
        {
          weight = std::bit_cast<float> (integer (op));
          if (!(weight > 0 && std::isfinite (weight)))
            throw std::invalid_argument ("invalid DNG gain");
        }
      facts.post_gain = std::move (map);
    }
  if (!bytes.empty ())
    throw std::invalid_argument ("partial DNG opcode");
}
}
