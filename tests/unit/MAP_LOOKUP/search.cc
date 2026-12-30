/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/location.hpp"
#include "session/map_settings.hpp"

#include <array>
#include <cmath>
#include <format>
#include <initializer_list>
#include <source_location>
#include <stdexcept>
#include <utility>

using namespace dt::geo;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error (
        std::format ("map search check failed at line {}", at.line ()));
}

static void
_line ()
{
  const auto results = parse_places (R"xml(<searchresults>
    <place lat="51.52" lon="-0.12" display_name="Route offline" type="city"
    boundingbox="51.477,51.563,-0.20,-0.04"
    geotext="LINESTRING(-0.20 51.477,-0.04 51.477,-0.04 51.563,-0.20 51.563)"/>
    </searchresults>)xml");
  const std::vector<point> route{
    { 51.477, -.20 }, { 51.477, -.04 }, { 51.563, -.04 }, { 51.563, -.20 }
  };
  _check (results.size () == 1 && results[0].outline == route);
}

static place
_one (std::string_view shape, std::string_view attrs = "",
      std::size_t limit = default_outline_nodes)
{
  const auto xml = std::format (R"xml(<searchresults>
    <place lat="51.52" lon="-0.12" display_name="lake &amp; valley" {} geotext="{}"/>
    </searchresults>)xml",
                                attrs, shape);
  auto result = parse_places (xml, limit);
  _check (result.size () == 1 && result.front ().search.has_value ());
  const auto &p = result.front ();
  _check (p.name == "lake & valley" && p.center == point{ 51.52, -.12 });
  _check (decode_place (encode_place (p)) == p);
  return std::move (result.front ());
}

static viewport
_locate (const place &entry)
{
  viewport map{ 854, 684 };
  map.locate (entry.center, *entry.search);
  return map;
}

static void
_frames ()
{
  constexpr auto box
      = R"(type="city" boundingbox="51.477,51.563,-0.20,-0.04")";
  for (const auto geometry :
       { "POINT(-.06 51.5)", "LINESTRING(0 0, 1 1)",
         "POLYGON((1 0, 2 0, 2 1, 1 0))", "", "MULTIPOINT((1 2))" })
    {
      const auto p = _one (geometry, box);
      const auto map = _locate (p);
      // 466 x 403 at z12, 932 x 805 at z13
      _check (map.zoom == 12 && std::abs (map.center.latitude - 51.52) < 1e-10
              && std::abs (map.center.longitude + .12) < 1e-10);
      const auto a = map.project ({ 51.50, -.16 }),
                 b = map.project ({ 51.54, -.08 });
      _check (std::abs (b.x - a.x - 233.017) < .001
              && std::abs (b.y - a.y + 187.24) < .001);
    }
  for (const auto &[type, zoom] :
       std::initializer_list<std::pair<std::string_view, int>>{
           { "city", 8 },
           { "hamlet", 8 },
           { "residential", 18 },
           { "residental", 18 },
           { "village", 18 },
           { "administrative", 17 },
           { "unknown", 12 },
           { "", 12 } })
    {
      const auto entry
          = _one ("POLYGON((2 3, 3 4, 4 2))", std::format ("type='{}'", type));
      const auto map = _locate (entry);
      _check (map.zoom == zoom && map.center == entry.center);
    }
  _check (_locate (_one ("")).zoom == 12);
  _check (
      _locate (_one ("", "boundingbox='51.51999,51.52001,-0.12001,-0.11999'"))
          .zoom
      == 19);
  for (const auto bad :
       { "0,1,2", "0,1,2,3,4", "1,0,2,3", "-91,1,2,3", "0,1,2,181",
         "nan,1,2,3", "0,1,,3", "0,1,2,3garbage" })
    _check (_locate (_one ("POINT(2 2)",
                           std::format ("type='city' boundingbox='{}'", bad)))
                .zoom
            == 8);

  const auto across = _locate (_one ("", "boundingbox='0,.5,179,-179'"));
  _check (across.zoom == 9 && std::abs (across.center.longitude) == 180);
  const auto wide = _locate (_one ("", "boundingbox='0,.5,-179,179'"));
  _check (wide.zoom == 1 && wide.center.longitude == 0);
  const auto world = _locate (_one ("", "boundingbox='-90,90,-180,180'"));
  _check (world.zoom == 1 && world.center == point{ 0, 0 });
}

static void
_markers ()
{
  const auto pin = _one ("POINT ( -0.06  +5.150e1 )");
  _check (pin.marker == place_marker::pin
          && pin.outline == std::vector<point>{ { 51.5, -.06 } });
  const auto short_line = _one ("LINESTRING (0 1, 2 3)", "", 2);
  _check (short_line.marker == place_marker::line
          && short_line.outline == std::vector<point>{ { 1, 0 }, { 3, 2 } });
  const auto back = _one ("LINESTRING(0 1,2 3,0 1)", "", 3);
  _check (back.marker == place_marker::line && back.outline.size () == 3
          && back.outline.back () == back.outline.front ());
  const std::vector<point> triangle{ { 0, 0 }, { 0, 1 }, { 1, 1 } };
  for (const auto shape :
       { "POLYGON ((0 0,1 0,1 1,0 0))", "POLYGON ((0 0,1 0,1 1))" })
    {
      const auto polygon = _one (shape, "", 3);
      _check (polygon.marker == place_marker::polygon
              && polygon.outline == triangle);
    }
  const auto tie
      = _one ("MULTIPOLYGON (((0 0,1 0,1 1,0 0)), ((2 2,3 2,3 3,2 2)))");
  _check (tie.outline == triangle);
  constexpr auto multi
      = "MULTIPOLYGON (((0 0,10 0,10 10,0 0)), ((2 2,3 2,3 3,2 3,2 2)))";
  const auto most = _one (multi, "", 7);
  _check (
      most.marker == place_marker::polygon
      && most.outline
             == std::vector<point>{ { 2, 2 }, { 2, 3 }, { 3, 3 }, { 3, 2 } });
  _check (_one ("POLYGON((0 0,10 0,10 10,0 0),(2 2,3 2,3 3,2 3,2 2))").outline
          == most.outline);
  _check (_one (multi, "", 6).marker == place_marker::none);
  for (const auto shape :
       { "LINESTRING(0 0,1 1,2 2,3 3)", "POLYGON((0 0,1 0,1 1,0 1,0 0))" })
    {
      const auto p
          = _one (shape, "type='city' boundingbox='0,.5,179,-179'", 3);
      _check (p.marker == place_marker::none && p.outline.empty ()
              && _locate (p).zoom == 9);
    }
  for (const auto shape :
       { "", "POINTLESS(1 2)", "POINT(1-2)", "POINT(1 2 3)", "POINT(+-1 2)",
         "POINT(nan 0)", "POINT(181 5)", "POINT(1 -91)", "POINT(0 0)foo",
         "MULTIPOINT((1 2))", "LINESTRING(1 2)", "LINESTRING(0 0,1 1,2)",
         "LINESTRING(0 0,1 1,)", "POLYGON((1 2, 3 4, 5 6junk))",
         "POLYGON((1 2,3 4,1 2))", "POLYGON((1 2,3 4,4 5),(3 4,5 6,7 8)",
         "MULTIPOLYGON(((1 2,3 4,4 5)),((bad)))" })
    {
      const auto p = _one (shape, "type='city'");
      _check (p.marker == place_marker::none && p.outline.empty ()
              && _locate (p).zoom == 8);
    }
}

static void
_limit ()
{
  std::string shape = "LINESTRING(0 0";
  for (int i = 1; i < max_outline_nodes; ++i)
    shape += i % 2 ? ",1 1" : ",0 0";
  const auto xml = [&]
    {
      return std::format ("<searchresults><place lat='0' lon='0' "
                          "geotext='{})'/></searchresults>",
                          shape);
    };
  const auto full = parse_places (xml (), max_outline_nodes);
  _check (full.size () == 1 && full[0].outline.size () == max_outline_nodes);
  _check (parse_places (xml ()).front ().marker == place_marker::none);
  shape += ",2 2";
  const auto excess = parse_places (xml (), max_outline_nodes);
  _check (excess.front ().marker == place_marker::none
          && excess.front ().outline.empty ());
}

static void
_results ()
{
  const auto results
      = parse_places (R"xml(<searchresults xmlns:f="urn:foreign">
    <place lat="0,1" lon="2"/><place lon="1"/><place lat="4" lon="1,2"/>
    <f:place lat="5" lon="6"/><place lat="0" lon="nan"/><place lat="0" lon="185"/>
    <place lat="1" lon="2" f:geotext="POINT(3 4)"/>
    <place lat="2" lon="3" geotext="LINESTRING(4 5,5 6)"/>
    </searchresults>)xml");
  _check (results.size () == 2 && results[0].center == point{ 1, 2 }
          && results[0].marker == place_marker::none
          && results[1].center == point{ 2, 3 }
          && results[1].marker == place_marker::line);
  const auto direct = decode_place ("('city', '1,2,3', [])");
  _check (!direct.search && direct.marker == place_marker::none
          && direct.center == point{ 1, 2, 3 }
          && decode_place (encode_place (direct)) == direct);
  const auto old = decode_place ("('old', '3,2', ['1,2', '2,1', '1,1'])");
  _check (!old.search && old.marker == place_marker::polygon
          && old.outline.size () == 3
          && decode_place (encode_place (old)) == old);
  for (auto malformed :
       { "()", "('name','bad',[])", "('name','0,0','city','',1,[])",
         "('name','0,0','city','',2,['0,1'])",
         "('name','0,0','city','',3,['0,1','2,3'])",
         "('name','0,0','city','1,2,3',0,[])", "('name','0,0','city','',4,[])",
         "('name','0,0,0','city','',0,[])",
         "('name','0,0','city','',1,['1,2,3'])",
         "('name','0,0','city','',1,['0,181'])" })
    {
      try
        {
          decode_place (malformed);
        }
      catch (const std::invalid_argument &)
        {
          continue;
        }
      _check (false);
    }
}

static void
_arcs ()
{
  const std::vector<point> line{ { 60, -10 }, { 60, 10 } };
  const auto arc = map_track (line, 100);
  _check (arc.front () == line.front () && arc.back () == line.back ()
          && arc.size () == 13);
  const auto rad = std::acos (-1.) / 180;
  const auto latitude
      = std::atan (std::tan (60 * rad) / std::cos (10 * rad)) / rad;
  _check (std::abs (arc[6].latitude - latitude) < 1e-10
          && std::abs (arc[6].longitude) < 1e-10);
  _check (map_track (line, 2) == line);
  const auto across = _locate (_one ("", "boundingbox='0,.5,179,-179'"));
  const auto crossing
      = map_track (std::array{ point{ 0, 179 }, point{ 0, -179 } }, 4);
  _check (crossing.size () == 4);
  double x = 0;
  for (auto p : crossing)
    {
      const auto next = across.project (p);
      _check (next.x > x && next.x < across.width
              && std::abs (p.longitude) >= 179);
      x = next.x;
    }
}

int
main ()
{
  _line ();
  _frames ();
  _markers ();
  _limit ();
  _results ();
  _arcs ();
}
