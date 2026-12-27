/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include <bit>
#include <cmath>
#include <cstdint>
#include <json-glib/json-glib.h>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
namespace dt::ops::film
{
using bytes = std::span<const std::uint8_t>;
class json
{
  JsonNode *node;

public:
  explicit json (JsonNode *n = nullptr) : node (n) {}
  json
  operator[] (const std::string &name) const
  {
    if (!node || !JSON_NODE_HOLDS_OBJECT (node))
      return json{};
    return json (
        json_object_get_member (json_node_get_object (node), name.c_str ()));
  }
  unsigned
  size () const
  {
    return node && JSON_NODE_HOLDS_ARRAY (node)
               ? json_array_get_length (json_node_get_array (node))
               : 0;
  }
  json
  at (unsigned i) const
  {
    if (i >= size ())
      throw std::invalid_argument ("unexpected film data dimensions");
    return json (json_array_get_element (json_node_get_array (node), i));
  }
  std::string
  text () const
  {
    return node && json_node_get_value_type (node) == G_TYPE_STRING
               ? json_node_get_string (node)
               : "";
  }
  double
  number (double fallback = NAN) const
  {
    if (!node || JSON_NODE_HOLDS_NULL (node))
      return fallback;
    auto type = json_node_get_value_type (node);
    if (type != G_TYPE_DOUBLE && type != G_TYPE_INT64)
      throw std::invalid_argument ("expected a number in film data");
    auto v = json_node_get_double (node);
    if (!std::isfinite (v))
      throw std::invalid_argument ("non-finite film data");
    return v;
  }
  bool
  enabled () const
  {
    return node && json_node_get_value_type (node) == G_TYPE_BOOLEAN
           && json_node_get_boolean (node);
  }
  void
  read (std::span<double> out) const
  {
    if (size () != out.size ())
      throw std::invalid_argument ("incorrect film data length");
    for (unsigned i = 0; i < size (); ++i)
      out[i] = at (i).number ();
  }
  void
  read_if (std::span<double> out) const
  {
    if (size ())
      read (out);
  }
};
class document
{
  std::unique_ptr<JsonParser, decltype (&g_object_unref)> parser{
    json_parser_new (), g_object_unref
  };

public:
  explicit document (bytes data)
  {
    if (data.empty ()
        || !json_parser_load_from_data (
            parser.get (), std::bit_cast<const char *> (data.data ()),
            data.size (), nullptr))
      throw std::invalid_argument ("invalid spektrafilm JSON");
  }
  json
  root () const
  {
    return json (json_parser_get_root (parser.get ()));
  }
};
}
