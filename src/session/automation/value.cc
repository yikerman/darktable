/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/value.h"

#include <cmath>
#include <json-glib/json-glib.h>
#include <stdexcept>

namespace dt::automation
{
static value
_read (JsonNode *node)
{
  switch (json_node_get_node_type (node))
    {
    case JSON_NODE_OBJECT:
      {
        record fields;
        JsonObjectIter it;
        json_object_iter_init (&it, json_node_get_object (node));
        const char *name;
        JsonNode *child;
        while (json_object_iter_next (&it, &name, &child))
          fields.insert_or_assign (name, _read (child));
        return fields;
      }
    case JSON_NODE_ARRAY:
      {
        list items;
        auto *array = json_node_get_array (node);
        for (guint i = 0; i < json_array_get_length (array); ++i)
          items.push_back (_read (json_array_get_element (array, i)));
        return items;
      }
    case JSON_NODE_VALUE:
      switch (json_node_get_value_type (node))
        {
        case G_TYPE_BOOLEAN:
          return bool (json_node_get_boolean (node));
        case G_TYPE_INT64:
          return std::int64_t (json_node_get_int (node));
        case G_TYPE_DOUBLE:
          // a number beyond a double would be written as null
          if (!std::isfinite (json_node_get_double (node)))
            throw std::invalid_argument ("JSON number out of range");
          return json_node_get_double (node);
        default:
          return std::string (json_node_get_string (node));
        }
    case JSON_NODE_NULL:
      return nullptr;
    }
  throw std::invalid_argument ("invalid JSON");
}

value
parse_json (std::string_view text)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (GError) error = nullptr;
  if (!json_parser_load_from_data (parser, text.data (), text.size (), &error))
    throw std::invalid_argument (error->message);
  auto *root = json_parser_get_root (parser);
  if (!root)
    throw std::invalid_argument ("empty JSON");
  return _read (root);
}

static JsonNode *
_write (const value &v)
{
  auto *node = json_node_alloc ();
  std::visit (
      [&] (const auto &x)
        {
          using T = std::remove_cvref_t<decltype (x)>;
          if constexpr (std::is_same_v<T, std::nullptr_t>)
            json_node_init_null (node);
          else if constexpr (std::is_same_v<T, bool>)
            json_node_init_boolean (node, x);
          else if constexpr (std::is_same_v<T, std::int64_t>)
            json_node_init_int (node, x);
          else if constexpr (std::is_same_v<T, double>)
            {
              if (std::isfinite (x))
                json_node_init_double (node, x);
              else
                json_node_init_null (node);
            }
          else if constexpr (std::is_same_v<T, std::string>)
            {
              g_autofree char *safe = g_utf8_make_valid (x.data (), x.size ());
              json_node_init_string (node, safe);
            }
          else if constexpr (std::is_same_v<T, list>)
            {
              g_autoptr (JsonArray) array = json_array_new ();
              for (const auto &item : x)
                json_array_add_element (array, _write (item));
              json_node_init_array (node, array);
            }
          else
            {
              g_autoptr (JsonObject) object = json_object_new ();
              for (const auto &[key, item] : x)
                json_object_set_member (object, key.c_str (), _write (item));
              json_node_init_object (node, object);
            }
        },
      static_cast<const value::base &> (v));
  return node;
}

std::string
write_json (const value &v)
{
  g_autoptr (JsonNode) node = _write (v);
  g_autofree char *text = json_to_string (node, false);
  return text;
}
}
