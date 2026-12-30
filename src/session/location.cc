/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/location.hpp"
#include "session/geotagging.hpp"

#include <algorithm>
#include <charconv>
#include <climits>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <libxml/parser.h>

namespace dt::geo
{
namespace
{
using document = std::unique_ptr<xmlDoc, decltype (&xmlFreeDoc)>;

document
_read (std::string_view input, const char *root)
{
  if (input.size () > INT_MAX)
    throw std::length_error ("map document is too large");
  constexpr int flags = XML_PARSE_NONET | XML_PARSE_NOERROR
                        | XML_PARSE_NOWARNING | XML_PARSE_NOBLANKS;
  document doc (xmlReadMemory (input.data (), int (input.size ()), nullptr,
                               nullptr, flags),
                xmlFreeDoc);
  if (!doc || doc->intSubset || doc->extSubset
      || !xmlDocGetRootElement (doc.get ())
      || !xmlStrEqual (xmlDocGetRootElement (doc.get ())->name, BAD_CAST root))
    throw std::invalid_argument ("invalid map document");
  return doc;
}

std::string
_value (xmlNode *node, const char *name = nullptr)
{
  std::unique_ptr<xmlChar, xmlFreeFunc> field (
      name ? xmlGetNoNsProp (node, BAD_CAST name) : xmlNodeGetContent (node),
      xmlFree);
  if (!field)
    return {};
  std::string value (reinterpret_cast<const char *> (field.get ()));
  const auto first = value.find_first_not_of (" \t\r\n");
  if (first == value.npos)
    return {};
  return value.substr (first, value.find_last_not_of (" \t\r\n") + 1 - first);
}

void
_each (xmlNode *parent, const char *name, const auto &action)
{
  for (auto *node = xmlFirstElementChild (parent); node;
       node = xmlNextElementSibling (node))
    if (xmlStrEqual (node->name, BAD_CAST name))
      action (node);
}

std::string
_child (xmlNode *node, const char *name)
{
  std::string text;
  _each (node, name, [&] (auto *element) { text = _value (element); });
  return text;
}

point
_position (xmlNode *node)
{
  auto pair = _value (node, "lat") + "," + _value (node, "lon");
  if (auto elevation = _child (node, "ele"); !elevation.empty ())
    pair += "," + elevation;
  return parse_point (pair);
}
}

std::vector<segment>
parse_gpx (std::string_view xml)
{
  auto doc = _read (xml, "gpx");
  std::vector<segment> result;
  _each (xmlDocGetRootElement (doc.get ()), "trk",
         [&] (auto *track)
           {
             const auto name = _child (track, "name");
             _each (
                 track, "trkseg",
                 [&] (auto *part)
                   {
                     segment section{ name, {} };
                     _each (
                         part, "trkpt",
                         [&] (auto *p)
                           {
                             const fix f{ _position (p),
                                          parse_time (_child (p, "time")) };
                             if (!section.samples.empty ()
                                 && f.time <= section.samples.back ().time)
                               {
                                 if (f.time == section.samples.back ().time
                                     && f.gps == section.samples.back ().gps)
                                   return;
                                 throw std::invalid_argument (
                                     "track point times must be increasing");
                               }
                             section.samples.push_back (f);
                           });
                     if (!section.samples.empty ())
                       result.push_back (std::move (section));
                   });
           });
  if (result.empty ())
    throw std::invalid_argument ("no timed GPX tracks found");
  return result;
}

namespace
{
struct coordinates
{
  std::string_view rest;

  bool
  space ()
  {
    const auto n = std::min (rest.find_first_not_of (" \t\r\n"), rest.size ());
    rest.remove_prefix (n);
    return n != 0;
  }

  bool
  take (std::string_view token)
  {
    space ();
    if (!rest.starts_with (token))
      return false;
    rest.remove_prefix (token.size ());
    return true;
  }

  bool
  number (double &value, double limit)
  {
    space ();
    if (rest.starts_with ('+'))
      {
        rest.remove_prefix (1);
        if (rest.starts_with ('-'))
          return false;
      }
    const auto [end, ec]
        = std::from_chars (rest.data (), rest.data () + rest.size (), value);
    if (ec != std::errc{} || !(std::abs (value) <= limit))
      return false;
    rest.remove_prefix (end - rest.data ());
    return true;
  }

  bool
  vertex (point &p)
  {
    return number (p.longitude, 180) && space () && number (p.latitude, 90);
  }
};

bool
_coordinate (coordinates text, double &value, double limit)
{
  return text.number (value, limit) && text.rest.empty ();
}

std::optional<place_bounds>
_box (std::string_view value)
{
  coordinates text{ value };
  place_bounds box{};
  if (text.number (box.south, 90) && text.take (",")
      && text.number (box.north, 90) && box.south <= box.north
      && text.take (",") && text.number (box.west, 180) && text.take (",")
      && text.number (box.east, 180) && text.rest.empty ())
    return box;
  return {};
}

bool
_path (coordinates &text, bool ring, std::size_t &remaining,
       std::vector<point> &chosen)
{
  if (!text.take ("("))
    return false;
  std::vector<point> vertices;
  do
    {
      point p{};
      if (!text.vertex (p))
        return false;
      const bool end = text.take (")");
      if (end && ring && !vertices.empty () && p == vertices.front ())
        break;
      if (!remaining)
        return false;
      --remaining;
      vertices.push_back (p);
      if (end)
        break;
      if (!text.take (","))
        return false;
    }
  while (true);
  if (vertices.size () < (ring ? 3u : 2u))
    return false;
  // the first longest ring wins, including across components
  // (libs/location.c:591-620)
  if (vertices.size () > chosen.size ())
    chosen = std::move (vertices);
  return true;
}

void
_geometry (place &entry, std::string_view value, std::size_t limit)
{
  coordinates text{ value };
  std::vector<point> points;
  place_marker marker;
  if (text.take ("POINT"))
    {
      point p{};
      if (!limit || !text.take ("(") || !text.vertex (p) || !text.take (")"))
        return;
      points.push_back (p);
      marker = place_marker::pin;
    }
  else if (text.take ("LINESTRING"))
    {
      if (!_path (text, false, limit, points))
        return;
      marker = place_marker::line;
    }
  else
    {
      const bool multi = text.take ("MULTIPOLYGON");
      if (!(multi ? text.take ("(") : text.take ("POLYGON")))
        return;
      do
        {
          if (!text.take ("("))
            return;
          do
            {
              if (!_path (text, true, limit, points))
                return;
            }
          while (text.take (","));
          if (!text.take (")"))
            return;
        }
      while (multi && text.take (","));
      if (multi && !text.take (")"))
        return;
      marker = place_marker::polygon;
    }
  if (text.rest.empty ())
    {
      entry.marker = marker;
      entry.outline = std::move (points);
    }
}
}

std::vector<place>
parse_places (std::string_view xml, std::size_t limit)
{
  auto doc = _read (xml, "searchresults");
  limit = std::min (limit, std::size_t (max_outline_nodes));
  auto *root = xmlDocGetRootElement (doc.get ());
  std::vector<place> result;
  if (root->ns)
    return result;
  _each (
      root, "place",
      [&] (auto *p)
        {
          point center{};
          if (p->ns
              || !_coordinate ({ _value (p, "lat") }, center.latitude, 90)
              || !_coordinate ({ _value (p, "lon") }, center.longitude, 180))
            return;
          auto &entry
              = result.emplace_back (_value (p, "display_name"), center);
          if (entry.name.empty ())
            entry.name = encode (center);
          entry.search = search_frame{ _value (p, "type"),
                                       _box (_value (p, "boundingbox")) };
          _geometry (entry, _value (p, "geotext"), limit);
        });
  return result;
}

std::string
encode_place (const place &entry)
{
  g_auto (GVariantBuilder) points;
  g_variant_builder_init (&points, G_VARIANT_TYPE ("as"));
  for (const auto &p : entry.outline)
    g_variant_builder_add (&points, "s", encode (p).c_str ());
  const auto center = encode (entry.center);
  const auto *name = entry.name.c_str ();
  g_autoptr (GVariant) value = nullptr;
  if (entry.search)
    {
      std::string box;
      if (const auto &b = entry.search->bounds)
        box = std::format ("{},{},{},{}", b->south, b->north, b->west,
                           b->east);
      value = g_variant_new ("(ssssias)", name, center.c_str (),
                             entry.search->type.c_str (), box.c_str (),
                             int (entry.marker), &points);
    }
  else
    value = g_variant_new ("(ssas)", name, center.c_str (), &points);
  g_autofree char *text = g_variant_print (value, false);
  return text;
}

place
decode_place (std::string_view text)
{
  const auto invalid
      = [] { throw std::invalid_argument (_ ("invalid location preset")); };
  const auto parse = [&] (const GVariantType *type)
    {
      return g_variant_parse (type, text.data (), text.data () + text.size (),
                              nullptr, nullptr);
    };
  g_autoptr (GVariant) value = parse (G_VARIANT_TYPE ("(ssssias)"));
  const char *name, *center;
  g_autoptr (GVariantIter) points = nullptr;
  place entry{};
  if (value)
    {
      const char *type, *box;
      gint32 marker;
      g_variant_get (value, "(&s&s&s&sias)", &name, &center, &type, &box,
                     &marker, &points);
      entry.search = search_frame{ type, _box (box) };
      const auto n = g_variant_iter_n_children (points);
      if ((*box && !entry.search->bounds)
          || !((marker == int (place_marker::none) && !n)
               || (marker == int (place_marker::pin) && n == 1)
               || (marker == int (place_marker::line) && n >= 2)
               || (marker == int (place_marker::polygon) && n >= 3)))
        invalid ();
      entry.marker = place_marker (marker);
    }
  else
    {
      value = parse (G_VARIANT_TYPE ("(ssas)"));
      if (!value)
        invalid ();
      g_variant_get (value, "(&s&sas)", &name, &center, &points);
      if (g_variant_iter_n_children (points) >= 3)
        entry.marker = place_marker::polygon;
    }
  const auto position = [&] (const char *coordinate)
    {
      const auto p = parse_point (coordinate);
      if (entry.search && p.elevation)
        invalid ();
      return p;
    };
  entry.name = name;
  entry.center = position (center);
  if (g_variant_iter_n_children (points) > max_outline_nodes)
    invalid ();
  const char *p;
  while (g_variant_iter_next (points, "&s", &p))
    entry.outline.push_back (position (p));
  return entry;
}
}
