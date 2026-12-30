/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/camera.hpp"
#include "codecs/input.h"
#include "runtime/photo.h"

#include <utility>

namespace dt::camera
{
namespace
{
render_frame
_preview (const pinned_source &source, const bound_target &monitor,
          std::stop_token stop)
{
  check_canceled (stop);
  const auto decoded = decode_source (source);
  const auto root = initial_edit (decoded);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto bounds = photo_bounds (*root, decoded);
  render_options options{ bounds };
  options.display = display_targets{ monitor, {} };
  options.scope = true;
  const auto request = capture_request (root, resources, options);
  check_canceled (stop);
  auto result = make_frame (*request, evaluate_photo (request, decoded));
  check_canceled (stop);
  return result;
}

// a finished import changes the catalog even if the user has disconnected
// or is looking at another camera. only the old device owns its progress
struct imports
{
  std::mutex mutex;
  std::vector<version_id> committed;
};

struct link
{
  std::filesystem::path database;
  std::unique_ptr<session> active;
  std::shared_ptr<imports> changes;
  std::vector<arrival> received;
  std::function<void ()> news{};

  void
  post (arrival file)
  {
    {
      std::lock_guard lock (changes->mutex);
      if (file.version)
        changes->committed.push_back (*file.version);
      received.push_back (std::move (file));
    }
    if (news)
      news ();
  }
};

using command = std::function<void (link &, report &, std::stop_token)>;
using clock = std::chrono::steady_clock;
}

struct controller::state
{
  std::filesystem::path database;
  work_queue &workers;
  bound_target monitor;
  provider driver;
  std::function<void ()> news;
  std::shared_ptr<imports> changes = std::make_shared<imports> ();
  std::shared_ptr<link> channel{};
  std::optional<job<report>> pending{};
  command next{};
  bool foreground = false, online = false, live = false, restart = false;
  bool leaving = false;
  clock::time_point due{};
  std::chrono::milliseconds period{ 67 };
  std::uint64_t generation = 0, requested = 0;
  clock::time_point next_frame{};

  void
  submit (command op, bool user)
  {
    // a transfer from the previous visit can still be in flight on entry
    if (std::exchange (restart, false))
      channel->active->restart_sequence ();
    foreground = user;
    requested = generation;
    pending = workers.submit (
        [owner = channel, op = std::move (op), user] (std::stop_token stop)
          {
            report reply;
            reply.completed = user;
            try
              {
                op (*owner, reply, stop);
              }
            catch (const job_canceled &)
              {
                reply.canceled = true;
              }
            catch (const disconnected &error)
              {
                reply.lost = true;
                reply.error = error.what ();
              }
            catch (const std::exception &error)
              {
                reply.error = error.what ();
              }
            return reply;
          },
        news);
    if (!pending)
      throw std::runtime_error ("camera queue closed");
  }

  void
  enqueue (command op)
  {
    if (!online)
      throw std::logic_error ("no camera connected");
    if (leaving || next || (pending && foreground))
      throw std::logic_error ("camera busy");
    if (pending)
      next = std::move (op);
    else
      submit (std::move (op), true);
  }
};

controller::controller (std::filesystem::path path, work_queue &workers,
                        bound_target monitor, provider driver,
                        std::function<void ()> news)
    : impl (new state{ std::move (path), workers, std::move (monitor),
                       std::move (driver), std::move (news) })
{
}

controller::~controller () { disconnect (); }
bool
controller::available () const
{
  return impl->driver.detect && impl->driver.connect;
}
bool
controller::connected () const
{
  return impl->online;
}
bool
controller::busy () const
{
  return impl->leaving || impl->next || (impl->foreground && impl->pending);
}

void
controller::disconnect ()
{
  auto &s = *impl;
  ++s.generation;
  s.next = {};
  if (s.pending)
    s.pending->cancel ();
  s.online = s.live = s.restart = s.leaving = false;
  s.due = s.next_frame = {};
  s.pending.reset ();
  // idle devices also need an off-UI-thread close. an in-flight task
  // retains the old handle until its final access, independent of this job
  if (s.channel)
    (void)s.workers.submit (
        [owner = std::exchange (s.channel, {})] (std::stop_token) {});
}

void
controller::cancel ()
{
  if (impl->leaving)
    return;
  if (!impl->online)
    {
      disconnect ();
      return;
    }
  ++impl->generation;
  impl->next = {};
  if (impl->pending)
    impl->pending->cancel ();
}

void
controller::leave ()
{
  if (busy ())
    cancel ();
  impl->leaving = impl->online;
}

void
controller::detect ()
{
  if (!available ())
    throw std::runtime_error ("camera support unavailable");
  disconnect ();
  impl->channel = std::make_shared<link> ();
  impl->submit (
      [scan = impl->driver.detect] (link &, report &r, std::stop_token stop)
        { r.devices = scan (stop); }, true);
}

void
controller::connect (address id, destination settings)
{
  if (!available ())
    throw std::runtime_error ("camera support unavailable");
  disconnect ();
  impl->channel = std::make_shared<link> ();
  impl->channel->changes = impl->changes;
  impl->channel->database = impl->database;
  impl->channel->news = impl->news;
  impl->submit (
      [id = std::move (id), settings = std::move (settings),
       open = impl->driver.connect] (link &w, report &r,
                                     std::stop_token stop) mutable
        {
          auto active = std::make_unique<session> (id, open (id, stop),
                                                   std::move (settings));
          r.properties = active->settings (stop);
          r.opened = active->supports ();
          r.target = active->target ();
          w.active = std::move (active);
        },
      true);
}

void
controller::start (destination settings)
{
  impl->enqueue (
      [settings = std::move (settings)] (link &w, report &r,
                                         std::stop_token stop) mutable
        {
          w.active->start (std::move (settings), stop);
          r.target = w.active->target ();
        });
}

void
controller::restart_sequence ()
{
  impl->restart = true;
}

void
controller::change (std::string key, value setting)
{
  impl->enqueue (
      [key = std::move (key), setting = std::move (setting)] (
          link &w, report &r, std::stop_token stop)
        {
          w.active->set (key, setting, stop);
          r.properties = w.active->settings (stop);
        });
}

void
controller::read_settings ()
{
  impl->enqueue ([] (link &w, report &r, std::stop_token stop)
                   { r.properties = w.active->settings (stop); });
}

void
controller::capture (sequence settings)
{
  impl->enqueue (
      [shots = std::move (settings)] (link &w, report &, std::stop_token stop)
        {
          auto store = catalog_store::existing (w.database);
          w.active->capture (
              store, shots, [&] (arrival file) { w.post (std::move (file)); },
              stop);
        });
}

void
controller::list ()
{
  impl->enqueue ([] (link &w, report &r, std::stop_token stop)
                   { r.files = w.active->files (stop); });
}

void
controller::download (std::vector<object> files)
{
  impl->enqueue (
      [files = std::move (files)] (link &w, report &r, std::stop_token stop)
        {
          auto store = catalog_store::existing (w.database);
          for (const auto &file : files)
            {
              try
                {
                  w.post (w.active->receive (store, file, stop));
                }
              catch (const job_canceled &)
                {
                  throw;
                }
              catch (const disconnected &)
                {
                  throw;
                }
              catch (const std::exception &e)
                {
                  if (!r.error.empty ())
                    r.error += "\n";
                  r.error += file.name + " - " + e.what ();
                }
            }
        });
}

void
controller::thumbnail (object file)
{
  impl->enqueue (
      [file = std::move (file), monitor = impl->monitor] (link &w, report &r,
                                                          std::stop_token stop)
        {
          r.image = _preview (w.active->thumbnail (file, stop), monitor, stop);
        });
}

void
controller::live (bool enabled)
{
  impl->enqueue (
      [enabled] (link &w, report &r, std::stop_token stop)
        {
          w.active->live (enabled, stop);
          r.streaming = enabled;
        });
  ++impl->generation;
}

void
controller::frame_rate (int fps)
{
  if (fps < 1 || fps > 60)
    throw std::invalid_argument ("invalid live view frame rate");
  impl->period = std::chrono::milliseconds ((1000 + fps - 1) / fps);
}

void
controller::set_monitor (bound_target monitor)
{
  impl->monitor = std::move (monitor);
  ++impl->generation;
}

report
controller::poll (bool monitor)
{
  auto &s = *impl;
  report r;
  if (s.pending)
    {
      const auto status = s.pending->status ();
      if (status != job_status::accepted && status != job_status::running)
        {
          auto done = std::exchange (s.pending, {});
          try
            {
              r = done->get ();
            }
          catch (const job_canceled &)
            {
              r.canceled = true;
              r.completed = s.foreground;
            }
          if (r.image
              && (s.requested != s.generation
                  || r.image->target () != s.monitor))
            r.image.reset ();
          if (r.opened)
            s.online = true;
          if (r.streaming)
            s.live = *r.streaming;
        }
    }
  {
    std::lock_guard lock (s.changes->mutex);
    r.imported = std::exchange (s.changes->committed, {});
    if (s.channel)
      r.arrivals = std::exchange (s.channel->received, {});
  }
  if (r.lost)
    {
      disconnect ();
      return r;
    }
  if (s.leaving)
    {
      // keep durable changes and current device state, never an old preview,
      // progress report or stream acknowledgement
      r = { .target = std::move (r.target),
            .properties = std::move (r.properties),
            .imported = std::move (r.imported) };
      if (!s.pending && !s.live)
        s.leaving = false;
    }
  if (!s.online || s.pending)
    return r;
  if (s.next)
    s.submit (std::exchange (s.next, {}), true);
  else if (s.leaving || !monitor)
    {
      if (s.live)
        {
          s.live = false;
          s.submit (
              [] (link &w, report &reply, std::stop_token stop)
                {
                  w.active->live (false, stop);
                  reply.streaming = false;
                },
              true);
        }
    }
  else if (clock::now () >= s.due)
    {
      const auto now = clock::now ();
      const bool preview = s.live && now >= s.next_frame;
      if (preview)
        s.next_frame = now + s.period;
      s.due = std::min (now + std::chrono::milliseconds (75),
                        s.live ? s.next_frame : clock::time_point::max ());
      s.submit (
          [monitor = s.monitor, live = preview] (link &w, report &found,
                                                 std::stop_token stop)
            {
              auto event = w.active->listen (stop);
              if (auto *file = std::get_if<object> (&event))
                {
                  auto store = catalog_store::existing (w.database);
                  w.post (w.active->receive (store, *file, stop));
                }
              else if (std::holds_alternative<settings_changed> (event))
                found.properties = w.active->settings (stop);
              if (live)
                {
                  try
                    {
                      found.image
                          = _preview (w.active->preview (stop), monitor, stop);
                    }
                  catch (const job_canceled &)
                    {
                      throw;
                    }
                  catch (const disconnected &)
                    {
                      throw;
                    }
                  catch (...)
                    {
                      found.streaming = false;
                      w.active->live (false, {});
                      throw;
                    }
                }
            },
          false);
    }
  else
    r.wait
        = std::chrono::ceil<std::chrono::milliseconds> (s.due - clock::now ());
  return r;
}
}
