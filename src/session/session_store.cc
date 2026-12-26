/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/session_store.h"
#include "catalog/catalog_schema/locations.h"

#include <utility>

namespace dt
{
document_session::document_session (version_info version,
                                    const valid_edit &initial,
                                    revision_resources resources)
    : editor (initial), resources (std::move (resources)), binding (version),
      durable (version.head ? std::optional (initial) : std::nullopt)
{
}

document_session
document_session::open (catalog_store &store, version_id id)
{
  auto version = find_version (store, id);
  if (!version)
    throw std::invalid_argument ("version is unavailable");
  if (version->head)
    {
      auto loaded = load_revision (store, *version->head);
      return document_session (*version, loaded.root,
                               std::move (loaded.resources));
    }

  edit initial{};
  initial.source = version->source;
  revision_resources resources;
  const auto file = resolve_source (store, initial.source);
  if (const auto *found = std::get_if<resolved_source> (&file))
    resources.originals.emplace (initial.source, found->source);
  else
    resources.originals.emplace (initial.source, std::nullopt);
  return document_session (*version, present (validate_order (initial)),
                           std::move (resources));
}

bool
document_session::dirty () const
{
  const auto live = editor.current ();
  return !durable || (live != *durable && *live != **durable);
}

bool
document_session::unsaved () const
{
  const auto live = editor.accepted ();
  return !durable || (live != *durable && *live != **durable);
}

save_snapshot
document_session::capture_save () const
{
  // a transient gesture is previewable and exportable, but has no undo entry
  // yet
  return { editor.id (), binding, editor.accepted (), resources };
}

asset_id
document_session::own (pinned_asset asset)
{
  const auto id = asset.id ();
  resources.assets.emplace (id, std::move (asset));
  return id;
}

std::optional<version_info>
commit_save (catalog_store &store, const save_snapshot &saved)
{
  catalog_write tx (store);
  auto stored = saved.expected;
  stored.head
      = save_revision (tx, saved.expected, saved.root, saved.resources);
  if (!stored.head)
    return {};
  tx.commit ();
  return stored;
}

std::optional<version_info>
save_apart (catalog_store &store, const save_snapshot &saved)
{
  if (const auto stored = commit_save (store, saved))
    return stored;
  catalog_write tx (store);
  if (!find_version (store, saved.expected.id))
    return {};
  auto stored
      = find_version (store,
                      catalog_detail::duplicate (tx, saved.expected.id, true))
            .value ();
  stored.head
      = save_revision (tx, stored, saved.root, saved.resources).value ();
  tx.commit ();
  return stored;
}

bool
document_session::acknowledge (const save_snapshot &saved,
                               const version_info &stored, edit_events &events)
{
  if (editor.id () != saved.session || binding.id != saved.expected.id
      || binding.head != saved.expected.head)
    return false;
  const bool branched = binding.id != stored.id;
  binding = stored;
  durable = saved.root;
  if (branched)
    events.publish (catalog_change{ { stored.id } });
  events.publish (saved_edit{ stored.id, *stored.head });
  return true;
}

bool
document_session::save (catalog_store &store, edit_events &events)
{
  if (editor.dragging ())
    return false;
  if (!dirty ())
    return true;
  const auto saved = capture_save ();
  const auto stored = commit_save (store, saved);
  if (!stored)
    return false;
  acknowledge (saved, *stored, events);
  return !editor.dragging () && !dirty ();
}
}
