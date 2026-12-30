/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/geotagging.hpp"
#include "session/location.hpp"
#include "session/map_settings.hpp"

namespace dt::geo
{
struct openstreetmap
{
};
using tile_layer
    = std::variant<std::monostate, std::filesystem::path, openstreetmap>;

std::string load_tile (const tile_layer &source, tile_id id,
                       std::stop_token stop);
std::vector<place> search_places (const std::string &name,
                                  std::stop_token stop,
                                  std::size_t limit = default_outline_nodes);
std::vector<segment> read_gpx (const std::filesystem::path &path,
                               std::stop_token stop);
}
