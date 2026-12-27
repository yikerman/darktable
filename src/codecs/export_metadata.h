/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"
#include "core/geo.h"
#include "core/metadata.h"

#include <set>
#include <span>
#include <vector>

namespace dt
{
// only selected values cross this boundary. tags and synonyms have already
// passed the caller's privacy and hierarchy policy
struct export_metadata
{
  metadata_fields text{};
  std::vector<std::string> authors{};
  std::optional<int> rating{}; // -1 rejected, 0 unrated
  std::set<std::string> flat_tags{}, hierarchical_tags{};
  std::optional<geo::point> location{};
  std::multimap<std::string, std::string> custom{};
  bool exif = false, iptc = false;
  std::optional<int> resolution{};
  bool operator== (const export_metadata &) const = default;
};

// raw TIFF and IIM payloads, without a container's segment headers
struct metadata_packets
{
  std::vector<std::uint8_t> exif{}, iptc{};
  std::string xmp{};
  std::span<const std::uint8_t> xmp_bytes () const;
  std::string exif_app1 () const;
  bool operator== (const metadata_packets &) const = default;
};

metadata_packets encode_metadata (const export_metadata &selected,
                                  pixel_rect processed);
std::string sidecar_packet (const export_metadata &selected);
}
