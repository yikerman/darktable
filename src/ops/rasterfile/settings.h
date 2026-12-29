/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/source.h"
#include "ir/masks/shape.h"

namespace dt
{
class device_chain;
struct operation_context;

namespace ops
{
struct rasterfile_view
{
  static constexpr bool
  monitor_codes ()
  {
    return true;
  }
};

struct rasterfile_settings
{
  static constexpr auto name = "rasterfile";
  static constexpr auto aliases = "raster|mask";
  enum class channels
  {
    all,
    red,
    green,
    blue,
    redgreen,
    redblue,
    greenblue
  };

  channels mode = channels::all;
  std::optional<asset_id> source{};
  int width = 0, height = 0;
  // empty for a stored gray plane, otherwise the name of the pinned RGB file
  std::string file{};
  bool operator== (const rasterfile_settings &) const = default;
};

struct rasterfile_import
{
  rasterfile_settings settings;
  pinned_asset data;
};

rasterfile_import import_rasterfile (pinned_asset file,
                                     rasterfile_settings::channels mode,
                                     std::string editable_file = {});
image_buffer rasterfile_plane (const rasterfile_settings &p,
                               const pinned_asset &data);
image_buffer rasterfile_mask (device_chain &chain,
                              const rasterfile_settings &p,
                              const operation_context &context,
                              sample_grid grid);
std::vector<stroke> rasterfile_paths (const rasterfile_settings &p,
                                      const pinned_asset &data);
}
}
