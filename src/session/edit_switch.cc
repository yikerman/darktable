/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_switch.h"
#include "catalog/activity.h"
#include "catalog/catalog_facts.h"
#include "ops/spektrafilm/pack.h"
#include "runtime/photo.h"

namespace dt
{
bound_image::bound_image (catalog_store &store, version_id version,
                          edit_events &events, exposure_facts facts)
    : bound_image (read_document (store, version), events, facts)
{
}

bound_image::bound_image (document_data data, edit_events &events,
                          exposure_facts facts)
    : document (std::move (data)), actions (document.editor, events, facts)
{
}

edit_switch::edit_switch (catalog_store &store, edit_events &events,
                          work_queue &workers, std::function<void ()> wake)
    : path (store.file ()), events (events), workers (workers),
      wake (std::move (wake))
{
}

edit_switch::~edit_switch () { cancel (); }

void
edit_switch::cancel ()
{
  pending.reset ();
  if (loading)
    loading->cancel ();
  loading.reset ();
}

void
edit_switch::cancel_drag ()
{
  if (bound)
    if (auto drag = bound->document.editor.dragging ())
      bound->actions.send (drag->session, end_drag{ *drag, true });
}

void
edit_switch::request (version_id version)
{
  const bool back
      = pending && bound && version == bound->document.version ().id;
  cancel ();
  if (!back)
    pending = version;
  cancel_drag ();
  save ();
  wake ();
}

bool
edit_switch::untouched () const
{
  // even an undo back to the opening state must preserve the redo branch
  return bound && !edited_on_open && bound->document.editor.untouched ();
}

bool
edit_switch::durable () const
{
  // undo can restore the previous head while its replacement is being written
  return !saving ()
         && (!bound
             || (!bound->document.unsaved ()
                 && !bound->document.editor.dragging ()));
}

void
edit_switch::save ()
{
  if (saving () || !bound || !bound->document.unsaved ())
    return;
  auto snapshot = bound->document.capture_save ();
  auto stored = writer.submit (
      [path = path, snapshot] (std::stop_token)
        {
          for (int attempt = 1;; ++attempt)
            try
              {
                auto store = catalog_store::existing (path);
                return save_apart (store, snapshot);
              }
            catch (const catalog_error &error)
              {
                if (!error.busy () || attempt == 3)
                  throw;
              }
        },
      wake);
  committing.emplace (std::move (snapshot), present (std::move (stored)));
}

std::optional<save_outcome>
edit_switch::poll_save ()
{
  auto done = take_finished (committing, &saving_edit::result);
  if (!done)
    return {};
  const auto stored = done->result.get ();
  auto &document = bound->document;
  const auto old = done->snapshot.expected.id;
  if (!stored)
    {
      document.abandon ();
      events.publish (catalog_change{ { old } });
      return save_outcome::removed;
    }
  // a same-version reload may have raced a completed edit
  if (loading && pending == old)
    {
      loading->cancel ();
      loading.reset ();
    }
  const auto before = document.editor.accepted ();
  invariant (document.acknowledge (done->snapshot, *stored, events));
  // a save observer may edit in turn, but cannot keep a leave pending forever
  if (document.editor.accepted () == before || !document.unsaved ())
    replies = 0;
  else if (++replies == 3)
    {
      replies = 0;
      return save_outcome::repeated;
    }
  return old == stored->id ? save_outcome::saved : save_outcome::branched;
}

std::optional<decoded_image>
edit_switch::poll_open ()
{
  if (!pending)
    return {};
  if (!durable ())
    {
      save ();
      return {};
    }
  if (auto ready = take_finished (loading))
    {
      auto opened = ready->get ();
      pending.reset ();
      auto next = std::make_shared<bound_image> (
          std::move (opened.data), events,
          camera_exposure (opened.source.facts));
      next->document.editor.bind_frame (
          geometry_of (original_frame (opened.source)));
      if (opened.film_pack)
        next->document.own (opened.film_pack->file);
      next->actions.film_pack = std::move (opened.film_pack);
      next->actions.film_preference = std::move (opened.film_preference);
      bound = std::move (next);
      edited_on_open = opened.edited;
      bound->actions.gesture_ended = wake;
      return std::move (opened.source);
    }
  if (!loading)
    {
      // the selected default belongs to the darkroom, independently of
      // the stock and table recorded in any photograph
      loading = workers.submit (
          [path = path, version = *pending,
           installed = bound ? bound->actions.film_pack : std::nullopt,
           previous = bound ? bound->actions.film_preference
                            : std::string{}] (std::stop_token stop)
            {
              check_canceled (stop);
              auto store = catalog_store::read_only (path);
              auto data = read_document (store, version);
              const bool edited = read_activity (store, version).edited;
              check_canceled (stop);
              if (!data.resources.originals.at (data.version.source))
                throw unavailable_original{};
              auto source = decode_original (*data.root, data.resources);
              check_canceled (stop);
              if (!data.version.head)
                data.root = initial_edit (source);
              auto preferred = saved_settings (store, "workflow")["asset"];
              auto pack = installed && preferred == previous
                              ? installed
                              : ops::film::default_pack (preferred);
              check_canceled (stop);
              return opened_image{ std::move (data), std::move (source),
                                   edited, std::move (pack),
                                   std::move (preferred) };
            },
          wake);
      if (!loading)
        throw std::runtime_error ("image queue closed");
    }
  return {};
}
}
