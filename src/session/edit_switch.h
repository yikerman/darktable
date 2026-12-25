/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/edit_action.h"
#include "session/session_store.h"

namespace dt
{
struct image_request
{
  version_id version;
  std::uint64_t sequence;
  bool operator== (const image_request &) const = default;
};

struct bound_image
{
  bound_image (catalog_store &store, version_id version, edit_events &events,
               exposure_facts facts = {});
  document_session document;
  edit_actions actions;
};

class edit_switch
{
public:
  explicit edit_switch (edit_events &events) : events (events) {}

  std::shared_ptr<bound_image>
  current () const
  {
    return bound;
  }
  std::optional<image_request>
  requested () const
  {
    return pending;
  }
  std::optional<image_request> request (catalog_store &store,
                                        version_id version);
  bool complete (image_request token, std::shared_ptr<bound_image> ready);
  bool open (catalog_store &store, version_id version);

private:
  edit_events &events;
  std::uint64_t sequence = 0;
  std::optional<image_request> pending;
  std::shared_ptr<bound_image> bound;
};
}
