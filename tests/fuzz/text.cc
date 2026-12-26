/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// descriptions, charts, places and commands that come from outside

#include "codecs/camera_facts.h"
#include "codecs/geotags.h"
#include "session/automation/value.h"
#include "session/chart/calibration.h"
#include "session/chart/layout.h"
#include "session/geotagging.hpp"
#include "session/location.hpp"
#include "tests/fuzz/fuzz.hpp"

#include <cmath>
#include <sstream>

using namespace dt;

static void
_calibration (const std::string &text)
{
  std::istringstream in (text);
  const auto read = chart::read_csv (in);
  // what was read can be saved, and is then the same
  std::ostringstream out;
  chart::write_csv (out, read);
  std::istringstream again (out.str ());
  require (chart::read_csv (again) == read);
}

static void
_chart (const std::string &text)
{
  std::istringstream in (text);
  for (const auto &cell : chart::read_cht (in).cells)
    require (std::isfinite (cell.start.x) && std::isfinite (cell.start.y)
             && std::isfinite (cell.end.x) && std::isfinite (cell.end.y));
}

static void
_command (std::string_view text)
{
  const auto value = automation::parse_json (text);
  require (automation::parse_json (automation::write_json (value)) == value);
}

static void
_places (std::string_view text)
{
  for (const auto &place : geo::parse_places (text))
    {
      require (std::isfinite (place.center.latitude)
               && std::isfinite (place.center.longitude));
      for (const auto &p : place.outline)
        require (std::isfinite (p.latitude) && std::isfinite (p.longitude));
    }
}

static void
_track (std::string_view text)
{
  for (const auto &segment : geo::parse_gpx (text))
    for (const auto &fix : segment.samples)
      require (std::isfinite (fix.gps.latitude)
               && std::isfinite (fix.gps.longitude));
}

void
fuzz (std::span<const std::uint8_t> bytes)
{
  const auto kind = choose (bytes, 8);
  const std::string content (text (bytes));
  try
    {
      switch (kind)
        {
        case 0:
          return _calibration (content);
        case 1:
          return _chart (content);
        case 2:
          return _command (content);
        case 3:
          return _places (content);
        case 4:
          geo::read_fields (bytes);
          return;
        case 5:
          read_camera (bytes);
          return;
        case 6:
          return _track (content);
        default:
          if (const auto number = fact_number (content))
            require (std::isfinite (*number));
        }
    }
  catch (const std::invalid_argument &)
    {
    }
  catch (const std::length_error &)
    {
    }
}
