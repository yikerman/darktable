/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "core/work_queue.h"
#include "session/edit_action.h"
#include "session/session_store.h"

namespace dt
{
struct bound_image
{
  bound_image (catalog_store &store, version_id version, edit_events &events,
               exposure_facts facts = {});
  bound_image (document_data data, edit_events &events, exposure_facts facts);
  document_session document;
  edit_actions actions;
};

struct unavailable_original : std::runtime_error
{
  unavailable_original () : std::runtime_error ("original is offline") {}
};

enum class save_outcome
{
  saved,
  branched,
  removed,
  repeated
};

// on the editor thread. only poll_open can replace the owner of an edit
class edit_switch
{
public:
  edit_switch (catalog_store &store, edit_events &events, work_queue &workers,
               std::function<void ()> wake);
  ~edit_switch ();

  std::shared_ptr<bound_image>
  current () const
  {
    return bound;
  }
  std::optional<version_id>
  requested () const
  {
    return pending;
  }
  bool untouched () const;
  void request (version_id version);
  void cancel ();
  void cancel_drag ();
  std::optional<decoded_image> poll_open ();

  void save ();
  std::optional<save_outcome> poll_save ();
  bool
  saving () const
  {
    return committing.has_value ();
  }
  bool durable () const;

private:
  struct saving_edit
  {
    save_snapshot snapshot;
    job<std::optional<version_info>> result;
  };
  struct opened_image
  {
    document_data data;
    decoded_image source;
    bool edited;
    std::optional<ops::film::installation> film_pack;
    std::string film_preference;
  };
  std::filesystem::path path;
  edit_events &events;
  work_queue &workers;
  std::function<void ()> wake;
  // a render or export can occupy every shared worker
  work_queue writer{ 1 };
  std::optional<saving_edit> committing;
  int replies = 0;
  std::optional<version_id> pending;
  std::optional<job<opened_image>> loading;
  std::shared_ptr<bound_image> bound;
  bool edited_on_open = false;
};
}
