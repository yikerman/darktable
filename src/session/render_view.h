/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/work_queue.h"
#include "ir/edit_events.h"
#include "ir/request.h"

namespace dt
{
struct render_frame;

struct view_frame
{
  request_id id;
  request_ptr request;
  std::shared_ptr<const render_frame> frame;
};

// one owner thread per receiver. workers borrow no part of the view.
class render_view
{
public:
  using frame_ptr = std::shared_ptr<const render_frame>;
  using renderer = std::function<frame_ptr (request_ptr, std::stop_token)>;

  render_view (session_id session, view_id view);
  render_view (const render_view &) = delete;
  ~render_view ();

  void observe (edit_events &events,
                std::function<void (const live_edit &)> changed);
  void hide ();
  void
  show ()
  {
    visible = true;
  }
  // the last frame stays visible while the next request lacks its original
  void supersede ();
  request_id request (request_ptr input);
  bool current (request_id id) const;

  // poll outside paint. a current failure is rethrown once, leaving the last
  // accepted frame available to draw. a cache hit may complete directly.
  // finished tells that another call is due, see work_queue::submit()
  bool poll (work_queue &queue, const renderer &render,
             std::function<void ()> finished = {});
  bool accept (request_id id, frame_ptr frame);
  bool
  busy () const
  {
    return bool (wanted);
  }
  std::shared_ptr<const view_frame>
  accepted () const
  {
    return displayed;
  }

private:
  struct submission
  {
    request_id id;
    request_ptr input;
  };

  struct in_flight
  {
    request_id id;
    job<frame_ptr> task;
  };

  void invalidate ();

  request_id latest;
  bool visible = true;
  std::shared_ptr<const submission> wanted;
  std::optional<in_flight> active;
  std::shared_ptr<const view_frame> displayed;
  edit_events::subscription subscription;
};
}
