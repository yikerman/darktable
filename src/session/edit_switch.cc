/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_switch.h"

namespace dt
{
bound_image::bound_image (catalog_store &store, version_id version,
                          edit_events &events, exposure_facts facts)
    : document (document_session::open (store, version)),
      actions (document.editor, events, facts)
{
}

std::optional<image_request>
edit_switch::request (catalog_store &store, version_id version)
{
  const image_request token{ version, ++sequence };
  pending.reset ();
  if (auto old = bound)
    {
      if (auto drag = old->document.editor.dragging ())
        old->actions.send (drag->session, end_drag{ *drag, true });
      // cancellation and publication can themselves trigger navigation
      if (sequence != token.sequence || !old->document.save (store, events))
        return {};
    }
  if (sequence != token.sequence)
    return {};
  pending = token;
  return token;
}

bool
edit_switch::complete (image_request token, std::shared_ptr<bound_image> ready)
{
  if (pending != token)
    return false;
  pending.reset ();
  if (!ready || ready->document.version ().id != token.version)
    return false;
  // never discard changes made while the requested image was loading
  if (bound
      && (bound->document.dirty () || bound->document.editor.dragging ()))
    return false;
  bound = std::move (ready);
  return true;
}

bool
edit_switch::open (catalog_store &store, version_id version)
{
  const auto token = request (store, version);
  if (!token)
    return false;
  try
    {
      return complete (*token,
                       std::make_shared<bound_image> (store, version, events));
    }
  catch (...)
    {
      complete (*token, {});
      throw;
    }
}
}
