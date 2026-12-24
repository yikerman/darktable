/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/session_store.h"

#include <utility>

namespace dt
{
document_session::document_session(version_info version, edit initial, revision_resources resources)
  : editor(std::move(initial)), resources(std::move(resources)), binding(version),
    durable(version.head ? editor.accepted() : nullptr)
{
}

document_session document_session::open(catalog_store &store, version_id id)
{
  auto version = find_version(store, id);
  if(!version) throw std::invalid_argument("version is unavailable");
  if(version->head)
  {
    auto loaded = load_revision(store, *version->head);
    return document_session(*version, *loaded.root, std::move(loaded.resources));
  }

  edit initial{};
  initial.source = version->source;
  revision_resources resources;
  const auto file = resolve_source(store, initial.source);
  if(const auto *found = std::get_if<resolved_source>(&file))
    resources.originals.emplace(initial.source, found->source);
  else
    resources.originals.emplace(initial.source, std::nullopt);
  return document_session(*version, std::move(initial), std::move(resources));
}

bool document_session::dirty() const
{
  const auto live = editor.current();
  return !durable || (live != durable && *live != *durable);
}

save_snapshot document_session::capture_save() const
{
  // a transient gesture is previewable and exportable, but has no undo entry yet
  return {editor.id(), binding, editor.accepted(), resources};
}

bool document_session::acknowledge(const save_snapshot &saved, revision_id head)
{
  if(editor.id() != saved.session || binding.head != saved.expected.head) return false;
  binding.head = head;
  durable = saved.root;
  return true;
}

bool document_session::save(catalog_store &store, edit_events &events)
{
  if(editor.dragging()) return false;
  if(!dirty()) return true;
  auto saved = capture_save();
  catalog_write tx(store);
  const auto head = save_revision(tx, saved.expected, saved.root, saved.resources);
  if(!head) return false;
  tx.commit();
  acknowledge(saved, *head);
  events.publish(saved_edit{binding.id, *head});
  return !editor.dragging() && !dirty();
}
}
