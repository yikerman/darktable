/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "session/geotagging.hpp"
#include "session/location.hpp"
#include "session/map_settings.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <cmath>
#include <exiv2/exiv2.hpp>
#include <numbers>
#include <source_location>

using namespace dt;
using namespace dt::geo;
using namespace std::chrono_literals;

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (!value)
    throw std::runtime_error (std::string ("check failed at line ")
                              + std::to_string (at.line ()));
}

static void
_invalid (auto run)
{
  try
    {
      run ();
    }
  catch (const std::invalid_argument &)
    {
      return;
    }
  throw std::runtime_error ("accepted invalid geography");
}

static void
_chart (const std::filesystem::path &path)
{
  cases::write_chart (path);
  auto file = Exiv2::ImageFactory::open (path.string ());
  file->readMetadata ();
  auto &exif = file->exifData ();
  exif["Exif.Photo.DateTimeOriginal"] = "2020:08:09 10:00:03";
  exif["Exif.Photo.SubSecTimeOriginal"] = "500";
  exif["Exif.Photo.OffsetTimeOriginal"] = "+02:00";
  exif["Exif.GPSInfo.GPSLatitudeRef"] = "S";
  exif["Exif.GPSInfo.GPSLatitude"] = "35/1 30/1 0/1";
  exif["Exif.GPSInfo.GPSLongitudeRef"] = "E";
  exif["Exif.GPSInfo.GPSLongitude"] = "179/1 45/1 0/1";
  exif["Exif.GPSInfo.GPSAltitudeRef"] = "1";
  exif["Exif.GPSInfo.GPSAltitude"] = "51/2";
  file->writeMetadata ();
}

static void
_coverage ()
{
  track_file file (parse_gpx (R"(<gpx><trk>
    <trkseg><trkpt lat="0" lon="20"><time>2020-08-09T08:00:20Z</time></trkpt>
    <trkpt lat="0" lon="30"><time>2020-08-09T08:00:30Z</time></trkpt></trkseg>
    <trkseg><trkpt lat="0" lon="0"><time>2020-08-09T08:00:00Z</time></trkpt>
    <trkpt lat="0" lon="10"><time>2020-08-09T08:00:10Z</time></trkpt></trkseg>
    </trk></gpx>)"));
  const photographs photos{ { { 1 }, { {}, "2020-08-09T09:59:59.999" } },
                            { { 2 }, { {}, "2020-08-09T10:00:00" } },
                            { { 3 }, { {}, "2020-08-09T10:00:15" } },
                            { { 4 }, { {}, "2020-08-09T10:00:20" } },
                            { { 5 }, { {}, "2020-08-09T10:00:30" } },
                            { { 6 }, { {}, "2020-08-09T10:00:30.001" } },
                            { { 7 }, {} } };
  const auto both = file.match (photos, "Europe/Berlin");
  _check (both.counts == std::vector<std::size_t>{ 3, 1 });
  _check (both.selected
          == std::vector<version_id>{ { 2 }, { 3 }, { 4 }, { 5 } });
  _check (both.times.empty () && both.locations.size () == 3
          && !both.locations.contains ({ 2 }));
  _check (std::abs (both.locations.at ({ 3 }).after.gps->longitude - 15)
          < 1e-10);
  _check (both.locations.at ({ 4 }).after.gps == point{ 0, 20 }
          && both.locations.at ({ 5 }).after.gps == point{ 0, 30 });
  file.enable (0, false);
  const auto second = file.match (photos, "Europe/Berlin");
  _check (second.counts == both.counts
          && second.selected == std::vector<version_id>{ { 5 } }
          && second.locations.size () == 1);
  const auto earlier = file.match (photos, "Europe/Berlin", -1ms);
  _check (earlier.times.at ({ 6 }).after.capture_time == "2020-08-09T10:00:30"
          && earlier.locations.at ({ 6 }).after.gps == point{ 0, 30 });
}

static void
_areas ()
{
  // verify Mercator scale over the reference interval (views/map.c:1026)
  const auto scale = [] (double latitude)
    {
      const auto rad = std::numbers::pi / 180;
      const auto y = (45 + latitude / 2) * rad;
      return std::log (std::tan (y + rad) / std::tan (y)) / (2 * rad);
    };
  const auto close
      = [] (double a, double b) { return std::abs (a - b) < 1e-10; };
  for (auto kind : { shape::ellipse, shape::rectangle })
    {
      const viewport map{ 854, 684, { 51.524, -.116 }, 13 };
      const auto area = map.new_region (kind);
      _check (area && area->kind == kind && contains (*area, map.center));
      const double radius = 128 * 360. / (256 * 8192);
      _check (close (area->vertices[0].longitude, -.116 - radius)
              && close (area->vertices[1].latitude,
                        51.524 + radius / scale (51.524)));
      for (double latitude : { -85., -30., 0., 50., 85. })
        {
          const viewport world{ 854, 684, { latitude, 179 }, 1 };
          const auto wide = world.new_region (kind);
          _check (wide && contains (*wide, world.center)
                  && !contains (*wide, { latitude, -1 }));
        }
      const region pacific{ "pacific", kind, { { -36, -179 }, { -34, 179 } } };
      const auto wider = resize_region (pacific, 1.1, 1);
      _check (wider && wider->name == "pacific" && wider->kind == kind
              && close (wider->vertices[0].longitude, -178.9)
              && close (wider->vertices[1].longitude, 178.9)
              && wider->vertices[1].latitude == -34);
      const auto moved = move_region (*wider, { 60, 13 });
      _check (moved && contains (*moved, { 60, 13 })
              && close (moved->vertices[0].longitude, 14.1)
              && close (moved->vertices[1].latitude,
                        60 + scale (-35) / scale (60)));
      const auto back = move_region (*moved, { -35, 180 });
      _check (back && close (back->vertices[1].latitude, -34)
              && contains (*back, { -35, -179 })
              && !contains (*back, { -35, 0 }));
      _check (!resize_region (pacific, 91, 1)
              && !resize_region (pacific, 1, 56));
    }
}

int
main ()
{
  cases::profile home;
  _coverage ();
  _areas ();
  const point original{ -35.5, 179.75, -25.5 };
  _check (parse_point (encode (original)) == original);
  _check (parse_point (" 1 , -2 ") == point{ 1, -2 });
  for (const auto value :
       { "-91,1", "5,181", "0,nan", "1,2,inf", "", "1,,3", "2,3,4,5" })
    _invalid ([&] { parse_point (value); });

  viewport map{ 800, 600, { -35, -179 }, 6 };
  const auto screen = map.project (original);
  _check (screen.x > 300 && screen.x < 400);
  map.zoom_at (screen, .75);
  _check (std::abs (map.project (original).x - screen.x) < 1e-9);
  _check (std::abs (map.project (original).y - screen.y) < 1e-9);
  map.pan (42, -3);
  map.width += 44;
  map.height += 18;
  const auto moved = map.project (original);
  _check (std::abs (moved.x - screen.x - 64) < 1e-9
          && std::abs (moved.y - screen.y - 6) < 1e-9);
  _check (std::abs (map.unproject (moved).latitude - original.latitude)
          < 1e-9);
  map.fit (std::array{ point{ 0, -179 }, point{ 0, 179 } });
  _check (std::abs (map.center.longitude) == 180 && map.zoom >= 8);
  bool first = false, last = false;
  for (auto tile : map.tiles ())
    {
      first |= tile.id.x == 0;
      last |= tile.id.x == (1 << tile.id.zoom) - 1;
      _check (tile.id.y >= 0 && tile.id.y < (1 << tile.id.zoom));
    }
  _check (first && last);
  {
    const version_id a{ 11 }, b{ 15 }, c{ 20 };
    const point south{ 51.50, -.16 }, north{ 51.54, -.08 };
    photographs photos{ { a, { south } }, { b, { north } }, { c, { north } } };
    viewport v{ 854, 684 };
    v.fit (std::array{ south }, true);
    _check (v.zoom == 15 && std::abs (v.center.latitude - 51.504) < 1e-8
            && std::abs (v.center.longitude + .156) < 1e-8);
    v.fit (std::array{ south, north }, true);
    const auto both = v.markers (photos, {}, nullptr, 25, 1, 100);
    _check (v.zoom == 13 && both.size () == 2
            && both.back ().versions == std::vector{ b, c }
            && both.back ().same_location);
    photos.erase (c);
    v.zoom = 6;
    _check (v.markers (photos, {}, nullptr, 25, 1, 100).size () == 2);
    v.zoom = 5;
    for (int move : { 0, 13, -33 })
      {
        v.pan (move, 7);
        const auto group = v.markers (photos, {}, nullptr, 25, 1, 100);
        _check (group.size () == 1 && !group.front ().same_location
                && group.front ().versions == std::vector{ b, a });
        const auto center = v.unproject (group.front ().position);
        _check (std::abs (center.latitude - 51.52) < 1e-8
                && std::abs (center.longitude + .12) < 1e-8);
      }
  }
  {
    // adjacent zoom-15 bins from the paired Shift-drag runs,
    // views/map.c:3523-3558
    const version_id a{ 1 }, b{ 2 }, c{ 3 };
    const viewport v{ 854, 684, { 51.504, -.155556 }, 15 };
    photographs nearby{ { a, { point{ 51.5, -.15996392 } } },
                        { b, { point{ 51.5, -.15914801 } } } };
    auto groups = [&] (int minimum)
      { return v.markers (nearby, {}, nullptr, 25, minimum, 100); };
    const auto separate = groups (2);
    _check (separate.size () == 2
            && separate.front ().versions == std::vector{ a }
            && separate.back ().versions == std::vector{ b });
    const auto pair = groups (3);
    _check (pair.size () == 1 && pair.front ().versions == std::vector{ b, a }
            && !pair.front ().same_location);
    _check (groups (4).size () == 2);
    nearby[c].gps = point{ 51.5, -.15824144 };
    for (int minimum : { 3, 4 })
      {
        const auto chain = groups (minimum);
        _check (chain.size () == 1
                && chain.front ().versions == std::vector{ c, b, a });
      }
    _check (groups (5).size () == 3);
  }
  const region box{ "pacific|south",
                    shape::rectangle,
                    { { -36, 179 }, { -34, -179 } } };
  const region ellipse{ "water", shape::ellipse, box.vertices };
  const region polygon{
    "water",
    shape::polygon,
    { { -36, 179 }, { -34, 179 }, { -34, -179 }, { -36, -179 } }
  };
  for (auto &area : { box, ellipse, polygon })
    _check (contains (area, original) && contains (area, { -35, -179.9 })
            && !contains (area, { -35, 0 }));
  _check (contains (box, { -36, 179 }) && !contains (ellipse, { -36, 179 })
          && contains (polygon, { -36, 179 }));

  {
    const std::array areas{ saved_region{ 8, box }, saved_region{ 5, ellipse },
                            saved_region{ 13, polygon } };
    const photographs points{
      { { 1 }, { point{ -36, 179 } } },    { { 2 }, { point{ -34, -179 } } },
      { { 3 }, { point{ -36, 180 } } },    { { 4 }, { point{ -34, -180 } } },
      { { 5 }, { point{ -35, -179.5 } } }, { { 6 }, { point{ -35, 179.5 } } },
      { { 7 }, { point{ -35, 0 } } },      { { 8 }, {} }
    };
    const auto counts = region_counts (areas, points);
    _check (counts == std::vector<std::size_t>{ 6, 4, 6 });
    _check (region_counts ({}, points).empty ()
            && region_counts (areas, {})
                   == std::vector<std::size_t>{ 0, 0, 0 });
    for (std::size_t i = 0; i < areas.size (); ++i)
      _check (counts[i]
              == std::size_t (std::ranges::count_if (
                  points,
                  [&] (const auto &entry)
                    {
                      const auto &gps = entry.second.gps;
                      return gps && contains (areas[i].value, *gps);
                    })));
  }

  const auto start = parse_time ("2020-08-09T08:00:00Z");
  _check (parse_time ("2020-08-09T10:00:03.500", "Europe/Berlin")
          == start + 3500ms);
  _check (parse_time (
              shift_time ("2020-08-09T10:00:03.500", "Europe/Berlin", -500ms))
          == start + 3s);
  _invalid ([] { parse_time ("2020-08-09T10:00:03.500", "unknown-zone"); });
  const auto places = parse_places (
      R"xml(<searchresults><place lat="5" lon="4" display_name="lake &amp; valley"
    geotext="POLYGON((1 2,3 4,5 6,1 2))"/></searchresults>)xml");
  _check (places.size () == 1 && places[0].name == "lake & valley"
          && places[0].outline.size () == 3
          && places[0].outline[0] == point{ 2, 1 });
  auto track = parse_gpx (
      R"(<gpx xmlns="http://www.topografix.com/GPX/1/1"><trk><name>walk</name><trkseg>
    <trkpt lat="0" lon="179"><time>2020-08-09T08:00:00Z</time><ele>42</ele></trkpt>
    <trkpt lat="0" lon="-179"><time>2020-08-09T08:00:10Z</time><ele>84</ele></trkpt>
    </trkseg><trkseg><trkpt lat="-1" lon="1"><time>2020-08-09T08:01:00Z</time></trkpt></trkseg></trk></gpx>)");
  _check (track.size () == 2 && track.front ().name == "walk");
  _check (interpolate (track, start) == point{ 0, 179, 42 }
          && interpolate (track, start + 60s) == point{ -1, 1 });
  const auto mid = interpolate (track, start + 5s);
  _check (mid && std::abs (mid->longitude) == 180 && mid->elevation == 63);
  _check (!interpolate (track, start - 1us)
          && !interpolate (track, start + 11s));
  track[0].enabled = false;
  _check (!interpolate (track, start));
  track[0].enabled = true;
  _invalid ([] { parse_gpx ("<gpx><trk/></gpx>"); });
  _invalid ([] { parse_gpx ("<!DOCTYPE gpx><gpx/>"); });
  _invalid (
      []
        {
          parse_gpx ("<gpx><trk><trkseg><trkpt lat='5' "
                     "lon='4'/></trkseg></trk></gpx>");
        });

  const auto path = home.home / "photo.tif";
  _chart (path);
  auto data = prepare_import (path);
  _check (parse_point (data.metadata.at ("gps")) == original);
  _check (data.metadata.at ("capture_time")
          == "2020-08-09T10:00:03.500+02:00");
  edit_events events;
  catalog_store store (home.database);
  _invalid (
      [&]
        {
          save_region (
              store, events,
              { "line", shape::polygon, { { 0, 0 }, { 1, 1 }, { 2, 2 } } });
        });
  auto saved = save_region (store, events, box);
  const auto a = import_photos (store, events, std::array{ data }).front ();
  const auto b = duplicate_version (store, events, a);
  _check (photos_within (store, saved.id) == std::vector{ a, b }
          && read_facts (store, a).tags.empty ());
  const auto photos = read_photos (store);
  _check (read_photos (store, {}).empty ());
  _check (read_photos (store, std::array{ a, a })
          == photographs{ { a, photos.at (a) } });
  _invalid ([&] { read_photos (store, std::array{ a, version_id{ -1 } }); });
  _check (photos.at (a).gps == original && photos.at (b) == photos.at (a));
  map.fit (std::array{ original });
  _check (map.markers (photos, {}, nullptr, 30, 2, 3).front ().versions
          == std::vector{ a, b });
  _check (map.markers (photos, {}, nullptr, 30, 3, 3).size () == 1);
  _check (map.markers (photos, {}, nullptr, 30, 3, 1).size () == 1);
  browse_session browse;
  browse.refresh (store, { .group_sources = true });
  _check (map.markers (photos, {}, &browse, 30, 1, 1).front ().versions
          == std::vector{ a });
  const auto plan = track_file (track).match (photos, "UTC", 1500ms);
  auto patch = plan.locations;
  for (auto &[id, change] : patch)
    change.before = plan.times.at (id).before;
  _check (patch.at (a).after.gps == mid);
  _check (map.markers (photos, patch, nullptr, 30, 1, 10).empty ());
  auto invalid = patch;
  invalid.at (b).before.capture_time.clear ();
  _invalid ([&] { geo::apply (store, events, invalid); });
  _check (read_photos (store) == photos);
  std::stop_source stop;
  stop.request_stop ();
  try
    {
      geo::apply (store, events, patch, stop.get_token ());
      return 2;
    }
  catch (const job_canceled &)
    {
    }
  _check (read_photos (store) == photos);
  int notices = 0;
  auto listener = events.subscribe ([&] (const edit_event &) { ++notices; });
  const auto change = geo::apply (store, events, patch);
  _check (notices == 1 && change.versions.size () == 2
          && read_photos (store).at (b).gps == mid);
  _check (photos_within (store, saved.id).empty ());
  _check (undo_facts (store, events, change) && read_photos (store) == photos);
  auto erased = photos.at (a);
  erased.gps.reset ();
  geo::apply (store, events, { { a, { photos.at (a), erased } } });
  _check (!read_photos (store).at (a).gps
          && read_photos (store).at (b).gps == original);
  auto renamed = save_region (store, events, polygon, saved);
  _check (renamed.id == saved.id
          && photos_within (store, saved.id) == std::vector{ b });
  _invalid ([&] { delete_region (store, events, saved); });
  const auto snapshot = home.home / "snapshot.db",
             restored = home.home / "restored.db";
  store.backup (snapshot);
  catalog_store::restore (snapshot, restored);
  auto second = catalog_store::read_only (restored);
  _check (regions (second).size () == 1
          && regions (second).front ().value == polygon);
  _check (read_photos (store) == read_photos (second));
  delete_region (store, events, renamed);
  _check (regions (store).empty ()
          && photos_within (store, saved.id).empty ());
}
