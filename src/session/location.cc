/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/location.hpp"
#include "session/geotagging.hpp"

#include <algorithm>
#include <climits>
#include <libxml/parser.h>
#include <sstream>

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
      name ? xmlGetProp (node, BAD_CAST name) : xmlNodeGetContent (node),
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

std::vector<place>
parse_places (std::string_view xml)
{
  auto doc = _read (xml, "searchresults");
  std::vector<place> result;
  _each (xmlDocGetRootElement (doc.get ()), "place",
         [&] (auto *p)
           {
             place entry{ _value (p, "display_name"), _position (p), {} };
             const auto outline = _value (p, "geotext");
             if (outline.starts_with ("POLYGON((") && outline.ends_with ("))"))
               {
                 std::istringstream ring (
                     outline.substr (9, outline.size () - 11));
                 ring.imbue (std::locale::classic ());
                 point vertex{};
                 while (ring >> vertex.longitude >> vertex.latitude)
                   {
                     encode (vertex);
                     entry.outline.push_back (vertex);
                     if (ring.get () != ',')
                       break;
                   }
                 if (entry.outline.size () > 1
                     && entry.outline.front () == entry.outline.back ())
                   entry.outline.pop_back ();
               }
             result.push_back (std::move (entry));
           });
  return result;
}
}
