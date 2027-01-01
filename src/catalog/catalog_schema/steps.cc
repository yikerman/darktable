/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/schema.h"

namespace dt
{
// 6: facts of the library. program state leaves the tags and the user's text
// leaves the camera's facts
static constexpr char _library_facts[] = R"SQL(
ALTER TABLE locations ADD COLUMN folder TEXT AS (rtrim(path, replace(path, '/', '')));
ALTER TABLE locations ADD COLUMN filename TEXT AS (substr(path, length(rtrim(path, replace(path, '/', ''))) + 1));
CREATE INDEX locations_by_folder ON locations(folder, filename);

-- a value of the version corrects the one of its original, an empty value clears it
INSERT OR IGNORE INTO version_metadata(version, key, value)
  SELECT v.id, m.key, m.value FROM source_metadata m JOIN versions v ON v.source = m.source
  WHERE m.key NOT IN ('make', 'model', 'width', 'height', 'capture_time', 'gps');
DELETE FROM source_metadata WHERE key NOT IN ('make', 'model', 'width', 'height', 'capture_time', 'gps');
UPDATE source_metadata SET key = 'full_' || key WHERE key IN ('width', 'height');

CREATE TABLE photo_groups(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  leader INTEGER NOT NULL,
  FOREIGN KEY(leader, id) REFERENCES versions(id, photo_group) DEFERRABLE INITIALLY DEFERRED
) STRICT;
CREATE INDEX photo_groups_by_leader ON photo_groups(leader);
INSERT INTO photo_groups(leader) SELECT min(id) FROM versions WHERE removed = 0 GROUP BY source ORDER BY 1;

-- times are milliseconds since 1970, NULL is never or unknown
CREATE TABLE new_versions(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  source BLOB NOT NULL REFERENCES sources,
  head INTEGER,
  initial INTEGER,
  removed INTEGER NOT NULL DEFAULT 0 CHECK(removed IN (0,1)),
  rating INTEGER NOT NULL DEFAULT 0 CHECK(rating BETWEEN 0 AND 5),
  rejected INTEGER NOT NULL DEFAULT 0 CHECK(rejected IN (0,1)),
  photo_group INTEGER REFERENCES photo_groups DEFERRABLE INITIALLY DEFERRED,
  position TEXT,
  imported INTEGER,
  changed INTEGER,
  exported INTEGER,
  printed INTEGER,
  edited INTEGER AS (head IS NOT initial),
  -- g sorts after every digit, so a key with more digits fits between any two
  sequence TEXT AS (coalesce(position, printf('%016xg', id))) UNIQUE,
  UNIQUE(id, photo_group),
  CHECK(removed = 0 OR (photo_group IS NULL AND position IS NULL)),
  FOREIGN KEY(head, source) REFERENCES revisions(id, source),
  FOREIGN KEY(initial, source) REFERENCES revisions(id, source)
) STRICT;
INSERT INTO new_versions(id, source, head, initial, removed, rating, rejected, photo_group, printed)
  SELECT id, source, head, (SELECT min(r.id) FROM revisions r WHERE r.source = v.source),
         removed, rating, rejected,
         CASE WHEN removed = 0 THEN (SELECT g.id FROM photo_groups g JOIN versions l ON l.id = g.leader
                                     WHERE l.source = v.source) END,
         (SELECT CAST(round((julianday(value) - 2440587.5) * 86400000) AS INTEGER) FROM version_metadata
          WHERE version = v.id AND key = 'print_time')
  FROM versions v;
UPDATE sqlite_sequence SET seq = (SELECT seq FROM sqlite_sequence WHERE name = 'versions')
  WHERE name = 'new_versions';
DROP TABLE versions;
ALTER TABLE new_versions RENAME TO versions;
CREATE INDEX versions_by_source ON versions(source);
CREATE INDEX versions_by_group ON versions(photo_group);
DELETE FROM version_metadata WHERE key = 'print_time';
-- collection deletes revisions and assets, which looks for references to each
CREATE INDEX versions_by_head ON versions(head);
CREATE INDEX versions_by_initial ON versions(initial);
CREATE INDEX revision_refs_by_target ON revision_refs(target);
CREATE INDEX revision_assets_by_asset ON revision_assets(asset);
CREATE INDEX handoffs_by_revision ON handoffs(revision);

-- number is NULL unless the whole text is one. compare and sort numbers by it
CREATE VIEW photo_metadata(version, key, value, number) AS
  SELECT version, key, value,
         CASE WHEN json_valid(value) THEN
           CASE WHEN json_type(value) IN ('integer', 'real') THEN CAST(value AS REAL) END END
  FROM (SELECT version, key, value FROM version_metadata WHERE value <> ''
        UNION ALL
        SELECT v.id, m.key, m.value FROM versions v JOIN source_metadata m ON m.source = v.source
        WHERE NOT EXISTS(SELECT 1 FROM version_metadata c WHERE c.version = v.id AND c.key = m.key));

-- every photograph in the library has one group, its own when it is alone
CREATE TRIGGER new_version AFTER INSERT ON versions WHEN NEW.removed = 0 AND NEW.photo_group IS NULL
BEGIN
  INSERT INTO photo_groups(leader) VALUES(NEW.id);
  UPDATE versions SET photo_group = last_insert_rowid() WHERE id = NEW.id;
END;
CREATE TRIGGER ungrouped_version AFTER UPDATE OF photo_group, removed ON versions
WHEN NEW.removed = 0 AND NEW.photo_group IS NULL
BEGIN
  INSERT INTO photo_groups(leader) VALUES(NEW.id);
  UPDATE versions SET photo_group = last_insert_rowid() WHERE id = NEW.id;
END;
CREATE TRIGGER left_group AFTER UPDATE OF photo_group ON versions
WHEN OLD.photo_group IS NOT NEW.photo_group
BEGIN
  DELETE FROM photo_groups WHERE id = OLD.photo_group
    AND NOT EXISTS(SELECT 1 FROM versions WHERE photo_group = OLD.photo_group);
  UPDATE photo_groups SET leader = (SELECT min(id) FROM versions WHERE photo_group = OLD.photo_group)
    WHERE id = OLD.photo_group AND leader = OLD.id;
END;
CREATE TRIGGER imported_version AFTER INSERT ON versions WHEN NEW.imported IS NULL
BEGIN
  UPDATE versions SET imported = CAST(round((julianday('now') - 2440587.5) * 86400000) AS INTEGER)
    WHERE id = NEW.id;
END;
CREATE TRIGGER changed_version AFTER UPDATE OF head ON versions
WHEN NEW.head IS NOT OLD.head AND NEW.removed = 0
BEGIN
  UPDATE versions SET changed = CAST(round((julianday('now') - 2440587.5) * 86400000) AS INTEGER)
    WHERE id = NEW.id;
END;

CREATE TABLE new_regions(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT UNIQUE NOT NULL,
  shape INTEGER NOT NULL CHECK(shape BETWEEN 0 AND 2),
  vertices TEXT NOT NULL
) STRICT;
INSERT INTO new_regions SELECT tag, substr(name, length('darktable|locations|') + 1), shape, vertices
  FROM map_regions JOIN tags ON id = tag;
CREATE TEMP TABLE program_tags AS SELECT id FROM tags
  WHERE id IN (SELECT tag FROM map_regions) OR name GLOB 'darktable|printed|*';
DELETE FROM version_tags WHERE tag IN (SELECT id FROM program_tags);
DELETE FROM tags WHERE id IN (SELECT id FROM program_tags);
DROP TABLE temp.program_tags;
DROP TABLE map_regions;
ALTER TABLE new_regions RENAME TO map_regions;

ALTER TABLE tags ADD COLUMN category INTEGER NOT NULL DEFAULT 0 CHECK(category IN (0,1));
ALTER TABLE tags ADD COLUMN private INTEGER NOT NULL DEFAULT 0 CHECK(private IN (0,1));
CREATE INDEX version_tags_by_tag ON version_tags(tag);
CREATE TABLE tag_synonyms(
  tag INTEGER NOT NULL REFERENCES tags ON DELETE CASCADE,
  name TEXT NOT NULL CHECK(name <> ''),
  PRIMARY KEY(tag, name)
) STRICT;

-- a preset belongs to one operation, a style to none
CREATE TABLE new_styles(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  operation TEXT NOT NULL DEFAULT '',
  name TEXT NOT NULL,
  description TEXT NOT NULL DEFAULT '',
  edit BLOB NOT NULL,
  automatic INTEGER NOT NULL DEFAULT 0 CHECK(automatic IN (0,1)),
  matching_only INTEGER NOT NULL DEFAULT 0 CHECK(matching_only IN (0,1)),
  rank INTEGER NOT NULL DEFAULT 0,
  UNIQUE(operation, name)
) STRICT;
INSERT INTO new_styles(id, operation, name, edit)
  SELECT id, CASE preset WHEN 1 THEN 'exposure' ELSE '' END, name, edit FROM styles;
DROP TABLE styles;
ALTER TABLE new_styles RENAME TO styles;
-- alternatives for the same key, all keys must hold
CREATE TABLE style_conditions(
  style INTEGER NOT NULL REFERENCES styles ON DELETE CASCADE,
  key TEXT NOT NULL,
  pattern TEXT,
  low REAL,
  high REAL,
  CHECK((pattern IS NULL) = (low IS NOT NULL OR high IS NOT NULL)),
  CHECK(low <= high)
) STRICT;
CREATE INDEX style_conditions_by_style ON style_conditions(style);

CREATE TABLE saved_settings(
  kind TEXT NOT NULL,
  name TEXT NOT NULL,
  value TEXT NOT NULL,
  PRIMARY KEY(kind, name)
) STRICT;

-- originals that were computed from others
CREATE TABLE derivations(
  source BLOB NOT NULL REFERENCES sources ON DELETE CASCADE,
  input BLOB NOT NULL REFERENCES sources,
  settings TEXT NOT NULL,
  PRIMARY KEY(source, input),
  CHECK(source <> input)
) STRICT;
)SQL";

// 7: versions of the same bytes can belong to different film rolls
static constexpr char _photo_locations[] = R"SQL(
ALTER TABLE versions ADD COLUMN location TEXT REFERENCES locations(path)
  ON UPDATE CASCADE ON DELETE SET NULL;
CREATE INDEX versions_by_location ON versions(location);
UPDATE versions SET location=(SELECT min(path) FROM locations
                              WHERE source=versions.source AND offline=0);

ALTER TABLE file_intents ADD COLUMN purpose TEXT NOT NULL DEFAULT 'file'
  CHECK(purpose IN ('file','local','trash'));
ALTER TABLE file_intents ADD COLUMN device INTEGER;
ALTER TABLE file_intents ADD COLUMN inode INTEGER;
ALTER TABLE file_intents ADD COLUMN keep_source INTEGER CHECK(keep_source IN (0,1));
CREATE TABLE managed_copies(
  path TEXT PRIMARY KEY REFERENCES locations(path) ON UPDATE CASCADE ON DELETE CASCADE,
  device INTEGER NOT NULL,
  inode INTEGER NOT NULL
) STRICT;
CREATE TABLE intent_versions(
  intent INTEGER NOT NULL REFERENCES file_intents ON DELETE CASCADE,
  version INTEGER NOT NULL UNIQUE REFERENCES versions,
  PRIMARY KEY(intent,version)
) STRICT;

CREATE TRIGGER bound_version AFTER INSERT ON versions
BEGIN
  UPDATE versions SET location=coalesce(NEW.location,
    (SELECT min(path) FROM locations WHERE source=NEW.source AND offline=0))
    WHERE id=NEW.id;
END;
CREATE TRIGGER check_binding BEFORE UPDATE OF location,source,removed ON versions
WHEN NEW.location IS NOT NULL
BEGIN
  SELECT raise(ABORT,'not a primary location') WHERE NOT EXISTS
    (SELECT 1 FROM locations WHERE path=NEW.location AND source=NEW.source AND offline=0);
  SELECT raise(ABORT,'pending deletion') WHERE NEW.removed=0 AND EXISTS
    (SELECT 1 FROM file_intents f JOIN intent_versions i ON i.intent=f.id
     WHERE f.old_path=NEW.location AND f.kind='delete');
END;
CREATE TRIGGER bound_location BEFORE UPDATE OF source,offline ON locations
WHEN EXISTS(SELECT 1 FROM versions WHERE location=OLD.path)
BEGIN
  SELECT raise(ABORT,'location in use');
END;
CREATE TRIGGER pending_version BEFORE UPDATE OF removed ON versions
WHEN NEW.removed<>OLD.removed AND EXISTS(SELECT 1 FROM intent_versions WHERE version=OLD.id)
BEGIN
  SELECT raise(ABORT,'pending file operation');
END;
)SQL";

// a save always gets a fresh identity, including a save after undo
static constexpr char _recipe_origins[] = R"SQL(
ALTER TABLE versions DROP COLUMN edited;
CREATE TABLE recipe_origins(
  revision INTEGER NOT NULL REFERENCES revisions ON DELETE CASCADE,
  initial INTEGER NOT NULL REFERENCES revisions ON DELETE CASCADE,
  automatic INTEGER NOT NULL CHECK(automatic IN (0,1)),
  PRIMARY KEY(revision,initial)
) STRICT;
CREATE INDEX recipe_origins_by_initial ON recipe_origins(initial);
CREATE VIEW version_history AS
  SELECT v.*, (v.head IS NOT v.initial AND r.revision IS NULL) AS edited,
         coalesce(r.automatic,0) AS automatic
  FROM versions v LEFT JOIN recipe_origins r ON r.revision=v.head AND r.initial=v.initial;
)SQL";

// unrelated originals can share a camera filename and timestamp
static constexpr char _camera_imports[] = R"SQL(
CREATE TABLE camera_imports(
  version INTEGER PRIMARY KEY REFERENCES versions ON DELETE CASCADE,
  basename TEXT NOT NULL,
  modified INTEGER NOT NULL CHECK(modified<>0)
) STRICT;
CREATE INDEX camera_imports_by_file ON camera_imports(basename,modified);
)SQL";

std::span<const char *const>
catalog_steps ()
{
  static constexpr const char *steps[]{ _library_facts, _photo_locations,
                                        _recipe_origins, _camera_imports };
  return steps;
}
}
