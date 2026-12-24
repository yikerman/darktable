/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/library.h"
#include "common/catalog_schema/locations.h"
#include "common/catalog_schema/sql.h"
#include "control/work_queue.h"
#include "develop/render/photo.h"
#include "libs/geotagging.hpp"

#include <algorithm>

namespace dt
{
photo_import prepare_import(const std::filesystem::path &file, std::stop_token stop)
{
  check_canceled(stop);
  const auto path = catalog_detail::location(file);
  if(!std::filesystem::is_regular_file(path)) throw std::invalid_argument("expected an original file");
  const auto bytes = pinned_source::read(path);
  if(!bytes) throw std::invalid_argument("unavailable original");
  check_canceled(stop);
  const auto decoded = decode_source(*bytes);
  check_canceled(stop);
  photo_import photo{path, initial_edit(decoded), geo::read_fields(bytes->bytes())};
  const auto &facts = decoded.facts;
  if(!facts.make.empty()) photo.metadata.emplace("make", facts.make);
  if(!facts.model.empty()) photo.metadata.emplace("model", facts.model);
  photo.metadata.emplace("width", std::to_string(facts.full.width));
  photo.metadata.emplace("height", std::to_string(facts.full.height));
  return photo;
}

std::vector<version_id> import_photos(catalog_store &store, edit_events &events,
                                      std::span<const photo_import> photos)
{
  catalog_change notice;
  std::vector<version_id> versions;
  catalog_write tx(store);
  for(const auto &photo : photos)
  {
    const auto source = photo.defaults.source;
    const auto id = catalog_detail::bind_source(tx, source, photo.location, notice);
    const auto version = find_version(store, id).value();
    if(!version.head)
    {
      revision_resources available;
      available.originals.try_emplace(source);
      if(!save_revision(tx, version, std::make_shared<const edit>(photo.defaults), available))
        throw std::logic_error("lost imported version");
      notice.versions.push_back(id);
    }

    bool added = false;
    for(const auto &[key, value] : photo.metadata)
      added |= statement(tx, "INSERT INTO source_metadata(source,key,value) VALUES(?,?,?)"
                             " ON CONFLICT DO NOTHING", source.bytes, key, value).run() != 0;
    if(added)
    {
      const auto siblings = catalog_detail::affected(tx, source);
      if(photo.metadata.contains("gps"))
        for(const auto sibling : siblings.versions) geo::index_import(tx, sibling);
      notice.versions.insert(notice.versions.end(), siblings.versions.begin(), siblings.versions.end());
    }
    else if(!version.head) geo::index_import(tx, id);
    versions.push_back(id);
  }

  std::ranges::sort(notice.versions);
  notice.versions.erase(std::unique(notice.versions.begin(), notice.versions.end()), notice.versions.end());
  tx.commit();
  if(!notice.versions.empty()) events.publish(std::move(notice));
  return versions;
}

library_item read_item(catalog_store &store, version_id id)
{
  // keep a single SQLite read snapshot while assembling the owned result
  statement row(store, "SELECT 1 FROM versions WHERE id=? AND removed=0", id.value);
  if(!row.step()) throw std::invalid_argument("unknown version");
  auto version = find_version(store, id).value();
  return {version, read_facts(store, id), read_metadata(store, version.source)};
}

std::vector<file_intent> recover_file_ops(catalog_store &store, edit_events &events)
{
  for(const auto &item : pending_file_ops(store)) reconcile_file_op(store, events, item.id);
  return pending_file_ops(store);
}
}
