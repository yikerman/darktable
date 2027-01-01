/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/camera.hpp"
#include "codecs/input.h"
#include "runtime/photo.h"

#include <algorithm>
#include <glib/gi18n.h>
#include <map>
#include <set>
#include <string_view>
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
  // only a selection hint, scoped to this open catalog. never an identity
  std::map<std::pair<std::string, std::int64_t>, std::set<version_id>>
      observations;

  bool
  known (catalog_store &store, const card_file &file)
  {
    if (!file.modified)
      return false;
    std::set<version_id> candidates;
    {
      std::lock_guard lock (mutex);
      const auto found
          = observations.find ({ file.remote.name, *file.modified });
      if (found == observations.end ())
        return false;
      candidates = found->second;
    }
    return std::ranges::any_of (
        candidates,
        [&] (version_id id) { return find_version (store, id).has_value (); });
  }
};

struct link
{
  std::filesystem::path database;
  std::unique_ptr<session> active;
  std::shared_ptr<imports> changes;
  std::vector<arrival> received;
  std::function<void ()> news{};

  void
  post (arrival file, std::optional<std::int64_t> modified = {})
  {
    {
      std::lock_guard lock (changes->mutex);
      if (file.version)
        {
          changes->committed.push_back (*file.version);
          if (modified)
            changes->observations[{ file.remote.name, *modified }].insert (
                *file.version);
        }
      received.push_back (std::move (file));
    }
    if (news)
      news ();
  }
};

using command = std::function<void (link &, report &, std::stop_token)>;
using clock = std::chrono::steady_clock;
enum class origin
{
  monitor,
  camera,
  user
};

void
_problem (report &r, std::string_view text)
{
  if (!r.error.empty ())
    r.error += "\n";
  r.error += text;
}
}

struct controller::state
{
  std::filesystem::path database;
  work_queue &workers;
  bound_target monitor;
  provider driver;
  std::function<void ()> news;
  delivery_queue queue;
  std::shared_ptr<imports> changes = std::make_shared<imports> ();
  std::shared_ptr<link> channel{};
  struct ordered_job
  {
    std::shared_ptr<std::optional<report>> reply;
    std::function<void ()> cancel;
  };
  std::optional<std::variant<job<report>, ordered_job>> pending{};
  struct request
  {
    command op;
    std::optional<delivery_kind> delivery;
  };
  std::optional<request> next{};
  origin active = origin::monitor;
  bool online = false, live = false, restart = false;
  bool leaving = false, bound = false;
  clock::time_point due{};
  std::chrono::milliseconds period{ 67 };
  std::uint64_t generation = 0, requested = 0;
  clock::time_point next_frame{};

  bool
  busy () const
  {
    return leaving || next || (pending && active != origin::monitor);
  }

  void
  submit (command op, origin from, std::optional<delivery_kind> delivery = {})
  {
    // a transfer from the previous visit can still be in flight on entry
    if (!leaving && std::exchange (restart, false))
      channel->active->restart_sequence ();
    active = from;
    requested = generation;
    auto run = [current = std::weak_ptr (channel), op = std::move (op),
                from] (std::stop_token stop)
      {
        report reply;
        reply.completed = from == origin::user;
        try
          {
            if (auto owner = current.lock ())
              op (*owner, reply, stop);
            else
              reply.canceled = true;
          }
        catch (const job_canceled &)
          {
            reply.canceled = true;
          }
        catch (const disconnected &error)
          {
            reply.lost = true;
            _problem (reply, error.what ());
          }
        catch (const std::exception &error)
          {
            _problem (reply, error.what ());
          }
        return reply;
      };
    if (delivery && queue.submit)
      {
        auto reply = std::make_shared<std::optional<report>> ();
        auto cancel = queue.submit (*delivery, std::move (run),
                                    [reply, wake = news] (report result)
                                      {
                                        *reply = std::move (result);
                                        if (wake)
                                          wake ();
                                      });
        pending.emplace (ordered_job{ std::move (reply), std::move (cancel) });
      }
    else
      {
        auto task = workers.submit (std::move (run), news);
        if (!task)
          throw std::runtime_error ("camera queue closed");
        pending.emplace (std::move (*task));
      }
  }

  void
  cancel ()
  {
    if (!pending)
      return;
    if (auto *ordered = std::get_if<ordered_job> (&*pending))
      ordered->cancel ();
    else
      std::get_if<job<report>> (&*pending)->cancel ();
  }

  std::optional<report>
  finished ()
  {
    if (!pending)
      return {};
    if (auto *ordered = std::get_if<ordered_job> (&*pending))
      return std::move (*ordered->reply);
    auto &task = std::get<job<report>> (*pending);
    const auto status = task.status ();
    if (status == job_status::accepted || status == job_status::running)
      return {};
    try
      {
        return task.get ();
      }
    catch (const job_canceled &)
      {
        return report{ .canceled = true, .completed = active == origin::user };
      }
  }

  std::string
  shutter_refusal (bool file_added = false) const
  {
    if (file_added)
      return _ ("capture not started - receiving a camera file");
    return queue.shutter_refusal ? queue.shutter_refusal () : std::string{};
  }

  void
  enqueue (command op, std::optional<delivery_kind> delivery = {})
  {
    if (!online)
      throw std::logic_error ("no camera connected");
    if (busy ())
      throw std::logic_error ("camera busy");
    if (pending)
      next.emplace (std::move (op), delivery);
    else
      submit (std::move (op), origin::user, delivery);
  }
};

controller::controller (std::filesystem::path path, work_queue &workers,
                        bound_target monitor, provider driver,
                        std::function<void ()> news, delivery_queue queue)
    : impl (std::make_unique<state> (std::move (path), workers,
                                     std::move (monitor), std::move (driver),
                                     std::move (news), std::move (queue)))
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
  return impl->busy ();
}

void
controller::disconnect ()
{
  auto &s = *impl;
  ++s.generation;
  s.next = {};
  s.cancel ();
  s.online = s.bound = s.live = s.restart = s.leaving = false;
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
  impl->cancel ();
}

void
controller::leave ()
{
  // a consumed file notification belongs to the mount, even between views
  if (impl->pending && impl->active == origin::user)
    cancel ();
  else
    impl->next.reset ();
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
        { r.devices = scan (stop); }, origin::user);
}

void
controller::connect (address id, destination settings)
{
  open (
      std::move (id), [settings = std::move (settings)] () mutable
        { return std::move (settings); }, true);
}

void
controller::mount (address id, std::function<destination ()> capture)
{
  open (std::move (id), std::move (capture), false);
}

void
controller::open (address id, std::function<destination ()> capture,
                  bool require_capture)
{
  if (!available ())
    throw std::runtime_error ("camera support unavailable");
  disconnect ();
  impl->channel = std::make_shared<link> ();
  impl->channel->changes = impl->changes;
  impl->channel->database = impl->database;
  impl->channel->news = impl->news;
  impl->submit (
      [id = std::move (id), capture = std::move (capture), require_capture,
       connect = impl->driver.connect] (link &w, report &r,
                                        std::stop_token stop)
        {
          auto active = std::make_unique<session> (id, connect (id, stop));
          if (require_capture)
            active->prepare_capture (capture ());
          else if (active->supports ().capture)
            try
              {
                active->prepare_capture (capture ());
              }
            catch (const std::exception &e)
              {
                r.error = std::string (_ ("set a valid capture destination "
                                          "and remount to use tethering"))
                          + " - " + e.what ();
              }
          r.properties = active->settings (stop);
          r.opened = active->supports ();
          r.target = active->target ();
          w.active = std::move (active);
        },
      origin::user);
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
  if (auto why = impl->shutter_refusal (); !why.empty ())
    throw std::invalid_argument (why);
  impl->enqueue (
      [shots = std::move (settings)] (link &w, report &, std::stop_token stop)
        {
          auto store = catalog_store::existing (w.database);
          w.active->capture (
              store, shots, [&] (arrival file) { w.post (std::move (file)); },
              stop);
        },
      delivery_kind::shutter);
}

void
controller::list (bool hints)
{
  impl->enqueue (
      [hints] (link &w, report &r, std::stop_token stop)
        {
          auto files = w.active->files (stop);
          if (hints)
            {
              auto store = catalog_store::read_only (w.database);
              for (auto &file : files)
                {
                  check_canceled (stop);
                  file.known = w.changes->known (store, file);
                }
            }
          r.files = std::move (files);
        });
}

static command
_transfer (std::vector<card_file> files, std::optional<download_batch> batch)
{
  return [files = std::move (files), batch = std::move (batch)] (
             link &w, report &r, std::stop_token stop) mutable
    {
      auto store = catalog_store::existing (w.database);
      // remote path order keeps companions together regardless of display
      // sorting
      if (batch)
        {
          std::ranges::sort (files, {}, &card_file::path);
          for (const auto &file : files)
            batch->select (file.path ());
        }
      for (const auto &file : files)
        {
          try
            {
              if (batch)
                w.post (w.active->receive (store, file, *batch, stop),
                        file.modified);
              else
                w.post (w.active->receive (store, file.remote, stop));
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
              _problem (r, file.remote.name + " - " + e.what ());
            }
        }
    };
}

void
controller::download (std::vector<card_file> files)
{
  impl->enqueue (_transfer (std::move (files), {}), delivery_kind::tether);
}

void
controller::import_card (std::vector<card_file> files, import_options settings)
{
  impl->enqueue (
      _transfer (std::move (files), download_batch{ std::move (settings) }),
      delivery_kind::card);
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
  if (auto done = s.finished ())
    {
      s.pending.reset ();
      r = std::move (*done);
      if (r.image
          && (s.requested != s.generation || r.image->target () != s.monitor))
        r.image.reset ();
      if (r.opened)
        {
          s.online = true;
          s.bound = bool (r.target);
        }
      if (r.streaming)
        s.live = *r.streaming;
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
  auto file = std::exchange (r.file_added, {});
  if (s.leaving)
    {
      // keep durable changes and current device state, never an old preview,
      // progress report or stream acknowledgement
      r = { .target = std::move (r.target),
            .properties = std::move (r.properties),
            .imported = std::move (r.imported) };
      if (!s.pending && !s.live && !file)
        s.leaving = false;
    }
  if (!s.online || s.pending)
    return r;
  // a shutter behind a monitor read is provisional. the earlier event
  // owns the camera and a backup may have claimed the catalog meanwhile
  if (s.next && s.next->delivery == delivery_kind::shutter)
    {
      if (auto why = s.shutter_refusal (file.has_value ()); !why.empty ())
        {
          s.next.reset ();
          r.completed = true;
          _problem (r, why);
        }
    }
  if (file)
    s.submit (_transfer ({ { std::move (*file) } }, {}), origin::camera,
              delivery_kind::tether);
  else if (s.next)
    {
      auto request = std::move (*s.next);
      s.next.reset ();
      s.submit (std::move (request.op), origin::user, request.delivery);
    }
  else if (s.leaving || !monitor || !s.bound)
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
              origin::user);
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
              check_canceled (stop);
              if (auto *added = std::get_if<object> (&event))
                {
                  found.file_added = std::move (*added);
                  return;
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
          origin::monitor);
    }
  else
    r.wait
        = std::chrono::ceil<std::chrono::milliseconds> (s.due - clock::now ());
  return r;
}
}
