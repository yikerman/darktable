/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/edit_session.h"
#include "session/render_view.h"
#include "tests/unit/support/edits.h"

#include <latch>
#include <stdexcept>

struct dt::render_frame
{
  int value;
};

using namespace dt;

static auto
_frame (int value)
{
  return std::make_shared<const render_frame> (value);
}

int
main ()
{
  const pinned_source source (std::array<std::uint8_t, 2>{ 1, 3 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 5 }, exposure_settings{ 1 } } };
  edit_session session (cases::valid (image));
  const auto a
      = capture_request (session.current (), resources, { { 7, 13, 5, 3 } });
  image.stack[0].params = exposure_settings{ 2 };
  session.apply (cases::valid (image));
  const auto b
      = capture_request (session.current (), resources, { { 7, 13, 5, 3 } });
  session.undo ();
  if (session.current () != a->closure.root)
    return 1;

  render_view view (session.id (), view_id{ 1 }),
      proof (session.id (), view_id{ 2 });
  const auto first = view.request (a);
  const auto second = view.request (b);
  const auto latest = view.request (a);
  const auto other = proof.request (a);
  if (view.accept (second, _frame (2)) || view.accept (other, _frame (8))
      || view.accept (first, _frame (1)))
    return 2;
  if (!view.accept (latest, _frame (3)) || view.accept (first, _frame (1))
      || view.accept (latest, _frame (4)))
    return 3;
  const auto shown = view.accepted ();
  if (!view.current (shown->id) || shown->request != a
      || shown->frame->value != 3)
    return 4;

  proof.hide ();
  proof.show ();
  if (proof.accept (other, _frame (5)) || proof.current (other)
      || proof.accepted () || view.accepted () != shown)
    return 5;

  // block the worker until a long burst of requests has settled
  work_queue queue;
  std::latch started (1), resume (1);
  auto occupy = queue.submit (
      [&] (std::stop_token)
        {
          started.count_down ();
          resume.wait ();
        });
  started.wait ();
  std::atomic<int> calls = 0;
  auto render = [&] (request_ptr request, std::stop_token)
    {
      ++calls;
      return _frame (request == b ? 2 : 1);
    };
  for (int i = 0; i < 1000; ++i)
    {
      view.request (i % 2 ? b : a);
      view.poll (queue, render);
    }
  resume.count_down ();
  occupy->get ();
  while (view.busy ())
    {
      view.poll (queue, render);
      std::this_thread::yield ();
    }
  const auto completed = view.accepted ();
  if (calls != 1 || !completed || completed->request != b
      || completed->frame->value != 2 || view.current (shown->id))
    return 6;

  // a failed request may leave old pixels visible but cannot revive an old
  // picker
  const auto failed = view.request (a);
  try
    {
      while (view.busy ())
        view.poll (queue,
                   [] (request_ptr, std::stop_token) -> render_view::frame_ptr
                     { throw std::runtime_error ("render failed"); });
      return 7;
    }
  catch (const std::runtime_error &)
    {
    }
  if (view.busy () || view.current (failed) || view.current (completed->id)
      || view.accepted () != completed)
    return 8;

  // a late failure belongs to the superseded request, even when both
  // generations use the identical immutable edit and source
  std::latch rendering (1), resume_failure (1);
  view.request (a);
  view.poll (queue,
             [&] (request_ptr, std::stop_token) -> render_view::frame_ptr
               {
                 rendering.count_down ();
                 resume_failure.wait ();
                 throw std::runtime_error ("obsolete failure");
               });
  rendering.wait ();
  view.request (b);
  const auto again = view.request (a);
  resume_failure.count_down ();
  while (view.busy ())
    {
      view.poll (queue, render);
      std::this_thread::yield ();
    }
  const auto restored = view.accepted ();
  if (calls != 2 || restored->id != again || restored->request != a
      || restored->frame->value != 1)
    return 9;

  // a worker racing close owns the request until it exits. another listener
  // can close that receiver before the edit notification reaches it.
  edit_events events;
  auto closing = std::make_unique<render_view> (session.id (), view_id{ 3 });
  auto closer
      = events.subscribe ([&] (const edit_event &) { closing.reset (); });
  int notifications = 0;
  closing->observe (events, [&] (const live_edit &) { ++notifications; });
  proof.observe (events, [&] (const live_edit &) { ++notifications; });
  proof.hide ();
  std::latch running (1), finish (1);
  bool canceled = false;
  closing->request (b);
  closing->poll (queue,
                 [&] (request_ptr captured, std::stop_token stop)
                   {
                     running.count_down ();
                     finish.wait ();
                     canceled = stop.stop_requested () && captured == b;
                     return _frame (7);
                   });
  running.wait ();
  events.publish (live_edit{ session.id (), session.current (), {} });
  finish.count_down ();
  queue.drain ();
  if (!canceled || notifications || closing)
    return 10;
  proof.show ();
  events.publish (live_edit{
      edit_session (cases::valid (image)).id (), session.current (), {} });
  events.publish (live_edit{ session.id (), session.current (), {} });
  if (notifications != 1)
    return 11;
  view.request (a);
  try
    {
      view.poll (queue, render);
      return 12;
    }
  catch (const std::runtime_error &)
    {
    }
  if (view.busy () || view.accepted () != restored)
    return 13;
}
