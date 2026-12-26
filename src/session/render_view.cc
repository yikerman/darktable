/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/render_view.h"

#include <stdexcept>
#include <utility>

namespace dt
{
render_view::render_view (session_id session, view_id view)
    : latest{ session, view, 0 }
{
}

render_view::~render_view ()
{
  subscription.reset ();
  hide ();
}

void
render_view::observe (edit_events &events,
                      std::function<void (const live_edit &)> changed)
{
  subscription = events.subscribe (
      [this, changed = std::move (changed)] (const edit_event &event)
        {
          const auto *edit = std::get_if<live_edit> (&event);
          if (visible && edit && edit->session == latest.session)
            changed (*edit);
        });
}

void
render_view::invalidate ()
{
  // a queued job holds a weak ticket. leave it in the single submission
  // slot until dequeued, so supersession cannot fill a stalled queue.
  wanted.reset ();
  if (active)
    {
      const auto state = active->task.status ();
      if (state == job_status::running)
        active->task.cancel ();
      else if (state != job_status::accepted)
        active.reset ();
    }
}

void
render_view::hide ()
{
  visible = false;
  invalidate ();
  displayed.reset ();
}

void
render_view::supersede ()
{
  invalidate ();
  ++latest.sequence;
}

request_id
render_view::request (request_ptr input)
{
  supersede ();
  if (visible)
    wanted = std::make_shared<const submission> (latest, std::move (input));
  return latest;
}

bool
render_view::current (request_id id) const
{
  return id == latest && (wanted || (displayed && displayed->id == id));
}

bool
render_view::accept (request_id id, frame_ptr frame)
{
  if (!wanted || id != latest)
    return false;
  auto input = wanted->input;
  invalidate ();
  if (!frame)
    throw std::invalid_argument ("render returned no frame");
  displayed = std::make_shared<const view_frame> (id, std::move (input),
                                                  std::move (frame));
  return true;
}

bool
render_view::poll (work_queue &queue, const renderer &render,
                   std::function<void ()> finished)
{
  if (active)
    {
      const auto status = active->task.status ();
      if (status == job_status::accepted || status == job_status::running)
        return false;
      auto done = std::move (*active);
      active.reset ();
      if (wanted && done.id == latest)
        {
          try
            {
              return accept (done.id, done.task.get ());
            }
          catch (...)
            {
              wanted.reset ();
              throw;
            }
        }
    }
  if (wanted)
    {
      auto task = queue.submit (
          [ticket = std::weak_ptr (wanted), render] (std::stop_token stop)
            {
              const auto work = ticket.lock ();
              if (!work)
                throw job_canceled{};
              check_canceled (stop);
              auto frame = render (work->input, stop);
              check_canceled (stop);
              return frame;
            },
          std::move (finished));
      if (!task)
        {
          wanted.reset ();
          throw std::runtime_error ("preview queue closed");
        }
      active.emplace (latest, std::move (*task));
    }
  return false;
}
}
