/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/variables.hpp"
#include "catalog/catalog_schema/sql.h"

#include <algorithm>
#include <glib.h>
#include <ranges>

namespace dt
{
namespace
{
using view = std::string_view;

std::string
_sidecar (std::filesystem::path path)
{
  if (path.empty ())
    return {};
  for (const char *extension : { ".txt", ".TXT" })
    {
      std::error_code error;
      if (std::filesystem::is_regular_file (path.replace_extension (extension),
                                            error))
        {
          g_autofree char *contents = nullptr;
          if (g_file_get_contents (path.c_str (), &contents, nullptr, nullptr))
            return "\n" + std::string (contents);
          break;
        }
    }
  return {};
}

// look up only definitions on paths to attached tags, by the indexed name
void
_tags (catalog_store &store, output_variables &v, tag_options options)
{
  if (v.local_tags.empty ())
    return;
  statement rows (store, R"SQL(
    WITH RECURSIVE paths(name,separator) AS (
      SELECT name,instr(name||'|','|') FROM tags
      JOIN version_tags ON tag=id WHERE version=?
      UNION ALL
      SELECT name,separator+instr(substr(name,separator+1)||'|','|')
      FROM paths WHERE separator<=length(name)
    )
    SELECT t.name,t.category,t.private,s.name FROM tags t
    LEFT JOIN tag_synonyms s ON s.tag=t.id AND ?
    WHERE t.name IN (SELECT substr(name,1,separator-1) FROM paths)
  )SQL",
                  v.id.value, int (options.synonyms));
  std::map<std::string, tag_definition, std::less<>> definitions;
  while (rows.step ())
    {
      auto &tag = definitions[rows.text (0)];
      tag.category = rows.integer (1);
      tag.is_private = rows.integer (2) && !options.include_private;
      if (!rows.is_null (3))
        tag.synonyms.insert (rows.text (3));
    }
  for (const auto &tag : v.local_tags)
    {
      bool hidden = false;
      for (auto part : tag | std::views::split ('|'))
        {
          const view path (tag.begin (), part.end ());
          const auto it = definitions.find (path);
          if (it == definitions.end ())
            {
              if (!options.omit_hierarchy)
                v.flat_tags.emplace (part.begin (), part.end ());
              continue;
            }
          const auto &def = it->second;
          if (def.is_private)
            {
              // only a private category hides the flat names of its children
              hidden = true;
              if (def.category)
                break;
            }
          else if (!def.category)
            {
              v.flat_tags.emplace (part.begin (), part.end ());
              v.flat_tags.insert_range (def.synonyms);
            }
        }
      if (!hidden)
        v.hierarchical_tags.insert (tag);
    }
}
}

static statement
_next_image (catalog_store &store)
{
  return statement (
      store, "SELECT coalesce(max(id),0)+1 FROM versions WHERE removed=0");
}

version_id
next_image_id (catalog_store &store)
{
  auto next = _next_image (store);
  next.step ();
  return { next.integer (0) };
}

output_variables
capture_variables (catalog_store &store, version_id id, tag_options options)
{
  output_variables v;
  {
    // keep the same SQLite read snapshot until all the facts are captured
    auto next = _next_image (store);
    next.step ();
    v.id = id;
    v.next_id = { next.integer (0) };
    v.path = version_location (store, id).value_or (std::filesystem::path{});
    const auto versions = location_versions (store, v.path);
    v.version = std::ranges::find (versions, id) - versions.begin ();
    v.multiple = versions.size () > 1;
    auto facts = read_facts (store, id);
    v.stars = facts.rejected ? -1 : facts.rating;
    v.labels = std::move (facts.labels);
    v.local_tags = std::move (facts.tags);
    v.metadata = effective_metadata (store, id);
    _tags (store, v, options);
    if (!options.local_categories)
      v.local_tags.clear ();
  }
  v.sidecar = _sidecar (v.path);
  return v;
}

output_variables
capture_output_variables (catalog_store &store, version_id id,
                          tag_options options, bool gps,
                          const std::set<std::string> &hidden)
{
  auto variables = capture_variables (store, id, options);
  for (const auto &key : hidden)
    variables.metadata.erase (key);
  if (!gps)
    variables.metadata.erase ("gps");
  return variables;
}
}
