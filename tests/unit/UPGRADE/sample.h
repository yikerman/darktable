/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/revision_refs.h"

#include <filesystem>
#include <fstream>
#include <iterator>

// an operation that existed at version 1 when the first fixtures were stored
namespace dt::cases
{
// the version this build pretends to support, see operation_fields.inc
extern std::uint32_t sample_version;
constexpr std::uint32_t last_sample = 4;

inline pinned_asset
sample_lut ()
{
  return pinned_asset (std::array<std::uint8_t, 4>{ 9, 0, 5, 2 });
}

inline pinned_source
sample_original ()
{
  return pinned_source (std::array<std::uint8_t, 1>{ 'a' });
}

inline operation_values
sample_values (operation_fields changed)
{
  operation_values out{ "sample",
                        { { "clip", true },
                          { "curve", std::vector<float>{ 0, .25f, 1 } },
                          { "lut", std::optional (sample_lut ().id ()) },
                          { "note", std::string ("dusk") } } };
  out.fields.merge (changed);
  return out;
}

// one enabled and one bypassed instance, sharing a mask of the first
inline edit
sample_edit (operation_fields first, operation_fields second)
{
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.output.bpc = 0;
  image.source = sample_original ().id ();
  image.stack = { { instance_id{ 4 }, sample_values (std::move (first)), true,
                    mask_id{ 2 }, .5f },
                  { instance_id{ 7 }, sample_values (std::move (second)),
                    false, mask_id{ 2 } } };
  image.masks
      = { { mask_id{ 2 }, { instance_id{ 4 }, sample_lut ().id () } } };
  return image;
}

inline std::vector<std::uint8_t>
read_bytes (const std::filesystem::path &path)
{
  std::ifstream in (path, std::ios::binary);
  if (!in)
    throw std::runtime_error ("cannot read " + path.string ());
  return { std::istreambuf_iterator<char> (in), {} };
}

inline void
write_bytes (const std::filesystem::path &path,
             const std::vector<std::uint8_t> &bytes)
{
  std::ofstream (path, std::ios::binary)
      .write (reinterpret_cast<const char *> (bytes.data ()), bytes.size ());
}
}
