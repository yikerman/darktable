/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "catalog/catalog_schema/sql.h"

#include <algorithm>
#include <fstream>
#include <glib/gi18n.h>
#include <ranges>

namespace dt
{
std::vector<tag_definition>
read_keywords (const std::filesystem::path &file)
{
  std::ifstream stream (file);
  std::vector<tag_definition> result;
  std::vector<std::size_t> lengths;
  std::string path, line;
  for (std::size_t number = 1; std::getline (stream, line); ++number)
    {
      std::string_view text = line;
      if (number == 1 && text.starts_with ("\xEF\xBB\xBF"))
        text.remove_prefix (3);
      const auto depth = text.find_first_not_of ("\t ,;");
      if (depth == text.npos)
        continue;
      text.remove_prefix (depth);
      text = text.substr (0, text.find_last_not_of ("\r,;") + 1);
      if (text.empty ())
        continue;
      const bool synonym = text.starts_with ('{') && text.ends_with ('}');
      const bool category = text.starts_with ('[') && text.ends_with (']');
      if (synonym || category)
        text = text.substr (1, text.size () - 2);
      const bool skip = !synonym && text.starts_with ('~');
      if (skip)
        text.remove_prefix (1);
      if (text.empty ()
          || !g_utf8_validate (text.data (), text.size (), nullptr)
          || text.find_first_of ("\r\t") != text.npos
          || (synonym && result.empty ()) || (!synonym && text.contains ('|')))
        throw std::invalid_argument (
            std::string (_ ("invalid keyword on line")) + " "
            + std::to_string (number));
      if (synonym)
        {
          result.back ().synonyms.emplace (text);
          continue;
        }
      if (depth < lengths.size ())
        lengths.resize (depth);
      path.resize (lengths.empty () ? 0 : lengths.back ());
      if (!path.empty ())
        path += '|';
      path += text;
      lengths.push_back (path.size ());
      if (!skip)
        result.push_back ({ path, category });
    }
  if (stream.bad () || !stream.eof ())
    throw std::runtime_error (_ ("could not read keywords"));
  return result;
}

void
write_keywords (const std::filesystem::path &file,
                std::span<const listed_tag> tags)
{
  // a separator sorts before any sibling suffix, including spaces and digits
  std::map<std::string, const tag_definition *> ordered;
  for (const auto &item : tags)
    {
      auto key = item.tag.name;
      std::ranges::replace (key, '|', '\0');
      ordered.emplace (std::move (key), &item.tag);
    }
  std::string output;
  std::vector<std::string_view> path;
  for (const auto &[key, tag] : ordered)
    {
      std::size_t depth = 0;
      for (auto component :
           std::views::split (std::string_view (tag->name), '|'))
        {
          std::string_view name (component);
          if (depth < path.size () && path[depth] == name)
            {
              ++depth;
              continue;
            }
          const bool category
              = tag->category
                && name.end () == tag->name.data () + tag->name.size ();
          if (name.find_first_of ("\r\n\t") != name.npos
              || name.starts_with ('~')
              || (!category
                  && (name.find_first_of (" ,;") == 0 || name.ends_with (',')
                      || name.ends_with (';')
                      || (name.starts_with ('[') && name.ends_with (']'))
                      || (name.starts_with ('{') && name.ends_with ('}')))))
            throw std::invalid_argument (
                _ ("tag cannot be represented in a keyword file"));
          path.resize (depth);
          path.push_back (name);
          output.append (depth++, '\t');
          if (category)
            output += '[';
          output += name;
          output += category ? "]\n" : "\n";
        }
      for (const auto &synonym : tag->synonyms)
        {
          if (synonym.empty ()
              || synonym.find_first_of ("\r\n\t") != synonym.npos)
            throw std::invalid_argument (_ ("invalid synonym"));
          output.append (depth, '\t');
          output += "{" + synonym + "}\n";
        }
    }
  g_autoptr (GError) error = nullptr;
  if (!g_file_set_contents_full (file.c_str (), output.data (), output.size (),
                                 G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error))
    throw std::runtime_error (error->message);
}

static std::string
_ids (std::span<const version_id> photos)
{
  std::string ids = "[";
  for (auto id : photos)
    {
      if (ids.size () > 1)
        ids += ',';
      ids += std::to_string (id.value);
    }
  return ids + "]";
}

field_values
selected_metadata (catalog_store &store, std::span<const version_id> photos)
{
  field_values result;
  statement rows (
      store,
      "SELECT key,value,sum(count(*)) OVER (PARTITION BY key) FROM "
      "photo_metadata "
      "WHERE version IN (SELECT value FROM json_each(?)) GROUP BY key,value",
      _ids (photos));
  while (rows.step ())
    {
      auto &values = result[rows.text (0)];
      values.insert (rows.text (1));
      if (std::size_t (rows.integer (2)) < photos.size ())
        values.emplace ();
    }
  return result;
}

std::map<std::string, std::size_t>
selected_tags (catalog_store &store, std::span<const version_id> photos)
{
  std::map<std::string, std::size_t> result;
  statement rows (
      store,
      "SELECT name,count(*) FROM version_tags JOIN tags ON id=tag "
      "WHERE version IN (SELECT value FROM json_each(?)) GROUP BY tag",
      _ids (photos));
  while (rows.step ())
    result.emplace (rows.text (0), rows.integer (1));
  return result;
}
}
