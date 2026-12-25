/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/source.h"

#include <map>
#include <string>

namespace dt
{
struct asset_reference
{
  std::filesystem::path path;
  asset_id expected;
};

using asset_manifest = std::map<std::string, asset_reference>;
using asset_pack = std::map<std::string, pinned_asset>;

// resolve once at capture. consumers receive bytes and logical slot names only
pinned_asset bind_asset (const asset_reference &reference);
asset_pack bind_pack (const asset_manifest &files);

struct bound_text
{
  std::string utf8;
  pinned_asset font;
  std::uint32_t face;
};

// expand template fields against the captured metadata before binding text
bound_text bind_text (std::string utf8, const asset_reference &font,
                      std::uint32_t face = 0);

struct inference_provider
{
  std::string name, runtime;
  int device;
  bool operator== (const inference_provider &) const = default;
};

struct bound_model
{
  pinned_asset graph;
  inference_provider provider;
  asset_pack files;
};

bound_model bind_model (const asset_reference &graph,
                        const inference_provider &expected,
                        std::span<const inference_provider> available,
                        const asset_manifest &files = {});

// a committed object mask needs no model or provider to render
pinned_asset encode_raster (const image_buffer &coverage);
image_buffer decode_raster (const pinned_asset &asset,
                            std::optional<pixel_rect> window = {});
}
