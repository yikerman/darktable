/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_schema/sql.h"
#include "tests/unit/support/profile.h"

#include <source_location>

namespace dt::cases
{
inline void
check (bool good,
       std::source_location where = std::source_location::current ())
{
  if (!good)
    throw std::runtime_error ("line " + std::to_string (where.line ()));
}

inline bool
rejected (auto action)
{
  try
    {
      action ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

// everything an undo has to restore, read without the functions under test.
// activity is a log and deliberately absent
inline std::string
library_state (catalog_store &store)
{
  std::string state;
  for (const char *table :
       { "SELECT 'v'||id||' '||rating||rejected||coalesce(photo_group,'-')||' "
         "'||coalesce(position,'-')||' '"
         "||coalesce(head,'-')||' '||coalesce(initial,'-') FROM versions "
         "WHERE removed=0 ORDER BY id",
         "SELECT 'g'||id||' '||leader FROM photo_groups ORDER BY id",
         "SELECT 't'||id||' '||name||category||private FROM tags ORDER BY id",
         "SELECT 's'||tag||' '||name FROM tag_synonyms ORDER BY tag,name",
         "SELECT 'a'||version||' '||tag FROM version_tags JOIN versions v ON "
         "v.id=version WHERE removed=0"
         " ORDER BY version,tag",
         "SELECT 'l'||version||' '||label FROM version_labels JOIN versions v "
         "ON v.id=version WHERE removed=0"
         " ORDER BY version,label",
         "SELECT 'm'||version||' '||key||'='||value FROM version_metadata "
         "JOIN versions v ON v.id=version"
         " WHERE removed=0 ORDER BY version,key",
         "SELECT 'o'||hex(source)||' '||key||'='||value FROM source_metadata "
         "ORDER BY source,key" })
    {
      statement rows (store, table);
      while (rows.step ())
        state += rows.text (0) + "\n";
    }
  return state;
}

// what the triggers and references promise after every write
inline void
check_groups (catalog_store &store)
{
  check (
      !statement (
           store,
           "SELECT 1 FROM versions WHERE (removed=1)<>(photo_group IS NULL)")
           .step ());
  check (!statement (store, "SELECT 1 FROM photo_groups g WHERE NOT EXISTS"
                            " (SELECT 1 FROM versions WHERE id=g.leader AND "
                            "photo_group=g.id AND removed=0)")
              .step ());
  check (!statement (store, "PRAGMA foreign_key_check").step ());
}
}
