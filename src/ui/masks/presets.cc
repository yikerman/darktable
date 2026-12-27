/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/layouts.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <glib/gi18n.h>
#include <json-glib/json-glib.h>
#include <string_view>

namespace dt::masks
{
namespace
{
[[noreturn]] void
_invalid ()
{
  throw std::invalid_argument (_ ("invalid mask group preset"));
}

JsonObject *
_object (JsonNode *node)
{
  if (!node || !JSON_NODE_HOLDS_OBJECT (node))
    _invalid ();
  return json_node_get_object (node);
}
JsonArray *
_array (JsonNode *node)
{
  if (!node || !JSON_NODE_HOLDS_ARRAY (node))
    _invalid ();
  return json_node_get_array (node);
}
std::string
_text (JsonNode *node)
{
  if (!node || json_node_get_value_type (node) != G_TYPE_STRING)
    _invalid ();
  return json_node_get_string (node);
}
std::string
_text (JsonObject *o, const char *name)
{
  auto *n = json_object_get_member (o, name);
  return n ? _text (n) : std::string{};
}
dt_masks_combine_t
_op (const std::string &name)
{
  static constexpr std::array ops{ "maximum",   "minimum", "difference", "sum",
                                   "exclusion", "product", "screen" };
  const auto p = std::ranges::find (ops, name);
  if (p == ops.end ())
    _invalid ();
  return dt_masks_combine_t (DT_MASKS_COMBINE_MAXIMUM + (p - ops.begin ()));
}

struct source
{
  JsonObject *object;
  std::string id, path;
};

struct parser
{
  std::map<std::string, JsonObject *> sources;
  preset_library library;

  // a group overlays a preset field by field. descendants and notes keep
  // their identity in the preset that actually supplied them
  void
  group (layout &out, source node, int parent, int depth)
  {
    if (depth > 8 || out.size () >= 65536)
      _invalid ();
    std::vector<source> chain{ std::move (node) };
    while (auto *ref = json_object_get_member (chain.back ().object, "preset"))
      {
        const auto id = _text (ref);
        auto it = sources.find (id);
        if (it == sources.end () || chain.size () >= 8)
          _invalid ();
        chain.push_back ({ it->second, id, "mask" });
      }
    const auto field = [&] (const char *key)
      {
        for (auto &s : chain)
          if (auto *n = json_object_get_member (s.object, key))
            return std::pair{ n, &s };
        return std::pair<JsonNode *, source *>{ nullptr, &chain.back () };
      };
    layout_node entry{ parent, DT_MASKS_COMBINE_MAXIMUM, 1, {} };
    if (auto *rule = field ("operator").first)
      entry.rule = _op (_text (rule));
    if (auto *name = field ("name").first)
      entry.name = _ (_text (name).c_str ());
    if (entry.name.size () > 1024)
      _invalid ();
    if (auto *opacity = field ("opacity").first)
      {
        const auto t = json_node_get_value_type (opacity);
        if (t != G_TYPE_INT64 && t != G_TYPE_DOUBLE)
          _invalid ();
        const auto value = json_node_get_double (opacity);
        if (!std::isfinite (value))
          _invalid ();
        entry.opacity = std::clamp (value, 0., 1.);
      }
    const auto [pages, owner] = field ("notes");
    auto key = _text (owner->object, "id");
    if (key.empty ())
      key = _text (owner->object, "name");
    entry.note = owner->id + "/" + (key.empty () ? owner->path : key);
    if (entry.note.size () > 63)
      _invalid ();
    if (pages)
      {
        auto *list = _array (pages);
        std::vector<std::string> notes;
        for (guint i = 0; i < json_array_get_length (list); ++i)
          notes.emplace_back (
              _ (_text (json_array_get_element (list, i)).c_str ()));
        library.notes.emplace (entry.note, std::move (notes));
      }
    const int here = out.size ();
    out.push_back (std::move (entry));
    if (auto [groups, from] = field ("groups"); groups)
      {
        auto *list = _array (groups);
        // the tree displays the last child first
        for (auto i = json_array_get_length (list); i > 0; --i)
          group (out,
                 { _object (json_array_get_element (list, i - 1)), from->id,
                   from->path + "." + std::to_string (i - 1) },
                 here, depth + 1);
      }
  }
};
}

preset_library
parse_presets (std::string_view json)
{
  g_autoptr (JsonParser) reader = json_parser_new ();
  g_autoptr (GError) error = nullptr;
  if (!json_parser_load_from_data (reader, json.data (), json.size (), &error))
    throw std::invalid_argument (error->message);
  auto *top = _object (json_parser_get_root (reader));
  auto *version = json_object_get_member (top, "version");
  if (!version || json_node_get_value_type (version) != G_TYPE_INT64
      || json_node_get_int (version) != 1)
    _invalid ();
  auto *list = _array (json_object_get_member (top, "presets"));
  parser p;
  for (guint i = 0; i < json_array_get_length (list); ++i)
    {
      auto *o = _object (json_array_get_element (list, i));
      auto id = _text (o, "id"), name = _text (o, "name");
      if (id.empty () || name.empty () || id.starts_with ("user:")
          || !p.sources
                  .emplace (id, _object (json_object_get_member (o, "mask")))
                  .second)
        _invalid ();
      auto description = _text (o, "description");
      p.library.presets.push_back (
          { id,
            _ (name.c_str ()),
            description.empty () ? "" : _ (description.c_str ()),
            {} });
    }
  for (auto &preset : p.library.presets)
    p.group (preset.nodes, { p.sources.at (preset.id), preset.id, "mask" }, -1,
             0);
  return std::move (p.library);
}

preset_library
load_presets (const std::filesystem::path &config)
{
  if (!config.empty ())
    {
      const auto file = config / "masks_group_presets.json";
      if (std::filesystem::exists (file))
        {
          std::ifstream stream (file);
          if (!stream)
            throw std::runtime_error (_ ("cannot read mask group presets"));
          return parse_presets (
              std::string (std::istreambuf_iterator<char> (stream), {}));
        }
    }
  static constexpr std::string_view data =
#include "mask_presets.inc"
      ;
  return parse_presets (data);
}
}
