/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/session_store.h"
#include "catalog/activity.h"
#include "catalog/catalog_schema/locations.h"

#include <utility>

namespace dt
{
document_session::document_session (document_data data)
    : editor (data.root), resources (std::move (data.resources)),
      binding (data.version), opening_initial (data.initial),
      durable (binding.head ? std::optional (data.root) : std::nullopt)
{
}

document_session
document_session::open (catalog_store &store, version_id id)
{
  return document_session (read_document (store, id));
}

document_data
read_document (catalog_store &store, version_id id)
{
  const auto record = catalog_detail::read_version (store, id);
  if (!record)
    throw std::invalid_argument ("version is unavailable");
  const auto &[version, baseline] = *record;
  if (version.head)
    {
      auto loaded = load_revision (store, *version.head);
      return { version, loaded.root, std::move (loaded.resources), baseline };
    }

  edit initial{};
  initial.source = version.source;
  revision_resources resources;
  const auto file = resolve_source (store, initial.source);
  if (const auto *found = std::get_if<resolved_source> (&file))
    resources.originals.emplace (initial.source, found->source);
  else
    resources.originals.emplace (initial.source, std::nullopt);
  return { version, present (validate_order (initial)), std::move (resources),
           baseline };
}

bool
document_session::differs (const valid_edit &live) const
{
  return !durable || editor.initial_after_reset () != durable_reset
         || (live != *durable && *live != **durable);
}

bool
document_session::dirty () const
{
  return differs (editor.current ());
}

bool
document_session::unsaved () const
{
  return differs (editor.accepted ());
}

save_snapshot
document_session::capture_save () const
{
  // a transient gesture is previewable and exportable, but has no undo entry
  // yet
  const auto reset = editor.initial_after_reset ();
  return { editor.id (), binding,         editor.accepted (),    resources,
           reset,        opening_initial, reset != durable_reset };
}

asset_id
document_session::own (pinned_asset asset)
{
  const auto id = asset.id ();
  resources.assets.emplace (id, std::move (asset));
  return id;
}

static std::optional<revision_id>
_save (catalog_write &tx, version_info version, const save_snapshot &saved)
{
  if (saved.change_initial || (saved.reset && version.id != saved.expected.id))
    {
      if (saved.reset)
        {
          // the next gesture can finish before the first save after discard
          version.head = save_revision (tx, version, saved.reset->root,
                                        saved.resources);
          if (!version.head)
            return {};
          mark_initial (tx, version.id, saved.reset->automatic);
          if (saved.root == saved.reset->root)
            return version.head;
        }
      else
        catalog_detail::restore_initial (tx, version.id,
                                         saved.opening_initial);
    }
  return save_revision (tx, version, saved.root, saved.resources);
}

std::optional<version_info>
commit_save (catalog_store &store, const save_snapshot &saved)
{
  catalog_write tx (store);
  auto stored = saved.expected;
  stored.head = _save (tx, stored, saved);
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
  stored.head = _save (tx, stored, saved).value ();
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
  durable_reset = saved.reset;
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
