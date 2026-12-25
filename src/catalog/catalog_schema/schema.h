/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <span>

namespace dt
{
// a new catalog is this first supported format followed by every step, so new
// and upgraded catalogs agree. an existing format or step never changes.
// revisions and styles keep their bytes: decoding upgrades edits
constexpr int first_catalog = 5;

// SQL taking first_catalog to the next version, and so on. foreign keys are
// not enforced during a step, but checked before the upgrade is committed
std::span<const char *const> catalog_steps ();

// a retained revision keeps its original identity even after its version
// disappears. head and source must always refer to the same photograph
constexpr char catalog_schema[] = R"SQL(
PRAGMA application_id = 0x4454464B;
PRAGMA user_version = 5;

CREATE TABLE sources(
  id BLOB PRIMARY KEY CHECK(length(id) = 32)
) STRICT;

CREATE TABLE locations(
  path TEXT PRIMARY KEY,
  source BLOB NOT NULL REFERENCES sources,
  offline INTEGER NOT NULL DEFAULT 0 CHECK(offline IN (0,1))
) STRICT;
CREATE INDEX locations_by_source ON locations(source);

CREATE TABLE revisions(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  source BLOB NOT NULL REFERENCES sources,
  edit BLOB NOT NULL,
  UNIQUE(id, source)
) STRICT;

CREATE TABLE versions(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  source BLOB NOT NULL REFERENCES sources,
  head INTEGER,
  removed INTEGER NOT NULL DEFAULT 0 CHECK(removed IN (0,1)),
  rating INTEGER NOT NULL DEFAULT 0 CHECK(rating BETWEEN 0 AND 5),
  rejected INTEGER NOT NULL DEFAULT 0 CHECK(rejected IN (0,1)),
  FOREIGN KEY(head, source) REFERENCES revisions(id, source)
) STRICT;
CREATE INDEX versions_by_source ON versions(source);

CREATE TABLE assets(
  id BLOB PRIMARY KEY CHECK(length(id) = 32),
  payload BLOB NOT NULL
) STRICT;

CREATE TABLE embedded_originals(
  source BLOB PRIMARY KEY REFERENCES sources REFERENCES assets
) STRICT;

CREATE TRIGGER immutable_revision BEFORE UPDATE ON revisions
BEGIN SELECT RAISE(ABORT, 'immutable revision'); END;
CREATE TRIGGER immutable_asset BEFORE UPDATE ON assets
BEGIN SELECT RAISE(ABORT, 'immutable asset'); END;

CREATE TABLE revision_assets(
  revision INTEGER NOT NULL REFERENCES revisions ON DELETE CASCADE,
  asset BLOB NOT NULL REFERENCES assets DEFERRABLE INITIALLY DEFERRED,
  PRIMARY KEY(revision, asset)
) STRICT;

CREATE TABLE revision_refs(
  revision INTEGER NOT NULL REFERENCES revisions ON DELETE CASCADE,
  target INTEGER NOT NULL REFERENCES revisions DEFERRABLE INITIALLY DEFERRED,
  PRIMARY KEY(revision, target)
) STRICT;

CREATE TABLE styles(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT UNIQUE NOT NULL,
  edit BLOB NOT NULL,
  preset INTEGER NOT NULL DEFAULT 0 CHECK(preset IN (0,1))
) STRICT;

CREATE TABLE style_assets(
  style INTEGER NOT NULL REFERENCES styles ON DELETE CASCADE,
  asset BLOB NOT NULL REFERENCES assets DEFERRABLE INITIALLY DEFERRED,
  PRIMARY KEY(style, asset)
) STRICT;

CREATE TABLE style_refs(
  style INTEGER NOT NULL REFERENCES styles ON DELETE CASCADE,
  target INTEGER NOT NULL REFERENCES revisions DEFERRABLE INITIALLY DEFERRED,
  PRIMARY KEY(style, target)
) STRICT;

CREATE TABLE tags(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT UNIQUE NOT NULL
) STRICT;

CREATE TABLE map_regions(
  tag INTEGER PRIMARY KEY REFERENCES tags ON DELETE CASCADE,
  shape INTEGER NOT NULL CHECK(shape BETWEEN 0 AND 2),
  vertices TEXT NOT NULL
) STRICT;

CREATE TABLE version_tags(
  version INTEGER NOT NULL REFERENCES versions ON DELETE CASCADE,
  tag INTEGER NOT NULL REFERENCES tags,
  PRIMARY KEY(version, tag)
) STRICT;

CREATE TABLE version_labels(
  version INTEGER NOT NULL REFERENCES versions ON DELETE CASCADE,
  label INTEGER NOT NULL CHECK(label BETWEEN 0 AND 4),
  PRIMARY KEY(version, label)
) STRICT;

CREATE TABLE version_metadata(
  version INTEGER NOT NULL REFERENCES versions ON DELETE CASCADE,
  key TEXT NOT NULL,
  value TEXT NOT NULL,
  PRIMARY KEY(version, key)
) STRICT;

CREATE TABLE source_metadata(
  source BLOB NOT NULL REFERENCES sources ON DELETE CASCADE,
  key TEXT NOT NULL,
  value TEXT NOT NULL,
  PRIMARY KEY(source, key)
) STRICT;

CREATE TABLE file_intents(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  source BLOB NOT NULL REFERENCES sources,
  kind TEXT NOT NULL CHECK(kind IN ('move','copy','delete')),
  old_path TEXT NOT NULL UNIQUE,
  new_path TEXT UNIQUE,
  token TEXT UNIQUE NOT NULL DEFAULT (lower(hex(randomblob(16))))
    CHECK(length(token)=32 AND token NOT GLOB '*[^0-9a-f]*'),
  cleanup INTEGER NOT NULL DEFAULT 0 CHECK(cleanup IN (0,1)),
  CHECK((kind = 'delete') = (new_path IS NULL))
) STRICT;

CREATE TABLE handoffs(
  key TEXT PRIMARY KEY,
  destination TEXT NOT NULL,
  item BLOB NOT NULL,
  revision INTEGER REFERENCES revisions,
  status TEXT NOT NULL CHECK(status IN ('pending','unknown','delivered','undelivered'))
) STRICT;
)SQL";

constexpr char portable_schema[] = R"SQL(
CREATE TABLE portable_document(
  root INTEGER PRIMARY KEY REFERENCES revisions,
  embedded INTEGER NOT NULL CHECK(embedded IN (0,1))
) STRICT)SQL";
}
