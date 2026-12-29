/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/file_ops.h"
#include "session/automation/pump.h"
#include "session/prepare_import.h"
#include "tests/unit/AUTOMATE/fixture.h"

#include <algorithm>
#include <semaphore>

using namespace dt;
using namespace dt::cases;
using automation::command_service;

namespace
{
struct workspace
{
  const profile &paths;
  catalog_store store;
  edit_events events;
  work_queue workers;
  const std::filesystem::path source = paths.home / "frame.tif";
  version_id image;
  workspace (const profile &paths, const char *name)
      : paths (paths), store (paths.home / name)
  {
    write_flat (source, .25f);
    image
        = import_photos (store, events, std::array{ prepare_import (source) })
              .front ();
  }
  record
  rate (int rating) const
  {
    return { { "images", list{ image.value } },
             { "rating", std::int64_t (rating) } };
  }
  void
  fence ()
  {
    workers.submit ([] (std::stop_token) {})->get ();
  }
};

struct gate
{
  std::binary_semaphore entered{ 0 }, release{ 0 };
  job<void> blocker;
  explicit gate (work_queue &workers)
      : blocker (workers
                     .submit (
                         [this] (std::stop_token)
                           {
                             entered.release ();
                             release.acquire ();
                           })
                     .value ())
  {
    entered.acquire ();
  }
  ~gate ()
  {
    release.release ();
    blocker.get ();
  }
};

void
_waiting (const profile &paths)
{
  workspace w (paths, "waiting.db");
  command_service service (w.store, w.events, w.workers);
  std::vector<outcome> replies;
  bool sent = false;
  const auto hook = w.events.subscribe (
      [&] (const auto &)
        {
          if (std::exchange (sent, true))
            return;
          service.submit ("set_rating", w.rate (5),
                          [&] (const reply &r)
                            {
                              replies.push_back (r.status);
                              service.submit (
                                  "set_rating", w.rate (3),
                                  [&] (const reply &next)
                                    { replies.push_back (next.status); });
                            });
          service.cancel ();
        });
  w.events.publish (catalog_change{ { w.image } });
  check (!service.poll ());
  check (replies == std::vector{ outcome::canceled, outcome::completed });
  check (read_facts (w.store, w.image).rating == 3);
}

void
_destroy (const profile &paths)
{
  workspace w (paths, "destroy.db");
  gate held (w.workers);
  std::vector<outcome> replies;
  {
    command_service service (w.store, w.events, w.workers);
    service.submit (
        "import_images", { { "paths", list{ w.source.string () } } },
        [&] (const reply &r)
          {
            replies.push_back (r.status);
            service.submit ("set_rating", w.rate (5), [&] (const reply &next)
                              { replies.push_back (next.status); });
          });
  }
  auto store = catalog_store::read_only (w.store.file ());
  check (replies == std::vector{ outcome::canceled, outcome::canceled });
  check (read_facts (store, w.image).rating == 1);
}

void
_prepared (const profile &paths)
{
  workspace w (paths, "prepared.db");
  const auto other = w.paths.home / "pending.tif";
  write_flat (other, .5f);
  std::vector<outcome> replies;
  int stores = 0, ends = 0;
  {
    command_service service (w.store, w.events, w.workers);
    service.add_destination ({ "local",
                               false,
                               [&] (const auto &)
                                 {
                                   ++stores;
                                   return handoff_status::delivered;
                                 },
                               {},
                               {},
                               [&] (const auto &, const auto &) { ++ends; } });
    const auto receive
        = [&] (const reply &r) { replies.push_back (r.status); };
    service.submit ("import_images", { { "paths", list{ other.string () } } },
                    receive);
    service.submit ("export_images",
                    { { "images", list{ w.image.value } },
                      { "format", "pfm" },
                      { "destination", "local" },
                      { "key", "prepared" } },
                    receive);
    w.fence ();
    check (replies.empty ());
  }
  auto store = catalog_store::read_only (w.store.file ());
  check (stores == 0 && ends == 1
         && replies == std::vector{ outcome::canceled, outcome::canceled });
  check (!read_activity (store, w.image).exported);
  check (!find_handoff (store, "prepared/" + std::to_string (w.image.value)));
  check (location_versions (store, other).empty ());
}

void
_published (const profile &paths)
{
  workspace w (paths, "published.db");
  const auto target = w.paths.output / "published.pfm",
             copy = w.paths.output / "copy.tif";
  std::vector<outcome> replies;
  {
    command_service service (w.store, w.events, w.workers);
    const auto receive
        = [&] (const reply &r) { replies.push_back (r.status); };
    service.submit ("export_images",
                    { { "images", list{ w.image.value } },
                      { "format", "pfm" },
                      { "out_path", target.string () } },
                    receive);
    service.submit ("copy_file",
                    { { "image", w.image.value }, { "to", copy.string () } },
                    receive);
    w.fence ();
    check (std::filesystem::file_size (target)
           && std::filesystem::exists (copy));
    check (replies.empty () && !read_activity (w.store, w.image).exported
           && pending_file_ops (w.store).size () == 1);
  }
  auto store = catalog_store::read_only (w.store.file ());
  check (replies == std::vector{ outcome::completed, outcome::completed });
  check (read_activity (store, w.image).exported
         && pending_file_ops (store).empty ()
         && std::ranges::contains (
             source_locations (store, find_version (store, w.image)->source),
             copy, &source_location::path));
}

void
_notifications (const profile &paths)
{
  workspace w (paths, "notifications.db");
  const auto owner = std::this_thread::get_id ();
  std::atomic<unsigned> completions{};
  int answers = 0;
  command_service service (w.store, w.events, w.workers,
                           { .wake = [&]
                               {
                                 if (std::this_thread::get_id () != owner)
                                   ++completions;
                               } });
  service.submit ("get_metadata", { { "image", w.image.value } },
                  [&] (const reply &r)
                    {
                      done (r);
                      check (owner == std::this_thread::get_id ());
                      ++answers;
                    });
  w.fence ();
  check (completions == 1 && !answers);
  check (!service.poll () && answers == 1);
}

void
_stopped (const profile &paths)
{
  workspace w (paths, "stopped.db");
  command_service service (w.store, w.events, w.workers);
  std::vector<outcome> replies;
  const auto receive = [&] (const reply &r) { replies.push_back (r.status); };
  bool once = false;
  auto hook = w.events.subscribe (
      [&] (const auto &)
        {
          if (std::exchange (once, true))
            return;
          service.submit ("set_rating", w.rate (4), receive);
          service.stop ();
          service.stop ();
          service.cancel ();
          service.submit ("set_rating", w.rate (5), receive);
        });
  w.events.publish (catalog_change{ { w.image } });
  check (!service.poll ());
  check (service.run ("set_rating", w.rate (3)).status == outcome::canceled);
  auto store = catalog_store::read_only (w.store.file ());
  check (read_facts (store, w.image).rating == 1
         && replies == std::vector{ outcome::canceled, outcome::canceled });
}

void
_stop_in_receiver (const profile &paths)
{
  workspace w (paths, "receiver.db");
  command_service service (w.store, w.events, w.workers);
  std::vector<outcome> replies;
  const auto receive = [&] (const reply &r) { replies.push_back (r.status); };
  bool once = false;
  auto hook = w.events.subscribe (
      [&] (const auto &)
        {
          if (std::exchange (once, true))
            return;
          service.submit ("set_rating", w.rate (2),
                          [&] (const reply &r)
                            {
                              receive (r);
                              service.stop ();
                              service.submit ("set_rating", w.rate (4),
                                              receive);
                              check (service.poll ());
                            });
          service.submit ("set_rating", w.rate (3), receive);
        });
  w.events.publish (catalog_change{ { w.image } });
  check (!service.poll ());
  auto store = catalog_store::read_only (w.store.file ());
  check (read_facts (store, w.image).rating == 2
         && replies
                == std::vector{ outcome::completed, outcome::canceled,
                                outcome::canceled });
}

void
_stop_before_render (const profile &paths)
{
  workspace w (paths, "before.db");
  for (bool begin : { false, true })
    {
      command_service service (w.store, w.events, w.workers);
      int begins = 0, stores = 0, ends = 0;
      service.add_destination ({ "local", false,
                                 [&] (const auto &)
                                   {
                                     ++stores;
                                     return handoff_status::delivered;
                                   },
                                 [&] (auto)
                                   {
                                     if (!begin)
                                       service.stop ();
                                     return true;
                                   },
                                 [&] (const auto &, auto, const auto &ids)
                                   {
                                     ++begins;
                                     service.stop ();
                                     return ids;
                                   },
                                 [&] (const auto &, const auto &)
                                   { ++ends; } });
      const auto target = paths.output / "unstarted.pfm";
      const auto result = service.run ("export_images",
                                       { { "images", list{ w.image.value } },
                                         { "out_path", target.string () },
                                         { "destination", "local" } });
      check (result.status == outcome::canceled && begins == int (begin)
             && ends == begins && !stores
             && !std::filesystem::exists (target));
    }
}

void
_during_store (const profile &paths)
{
  workspace w (paths, "store.db");
  auto second = paths.home / "second.tif";
  write_flat (second, .75f);
  const auto other = import_photos (w.store, w.events,
                                    std::array{ prepare_import (second) })
                         .front ();
  command_service service (w.store, w.events, w.workers);
  int ends = 0;
  std::vector<version_id> sent;
  service.add_destination ({ "local",
                             false,
                             [&] (const automation::delivered_file &file)
                               {
                                 sent.push_back (file.version);
                                 service.stop ();
                                 return handoff_status::delivered;
                               },
                             {},
                             {},
                             [&] (const auto &, const auto &) { ++ends; } });
  const auto result = service.run (
      "export_images", { { "images", list{ w.image.value, other.value } },
                         { "destination", "local" },
                         { "key", "job" },
                         { "format", "pfm" } });
  auto store = catalog_store::read_only (w.store.file ());
  const auto delivery = [&] (version_id id)
    { return find_handoff (store, "job/" + std::to_string (id.value)); };
  check (result.status == outcome::canceled && ends == 1
         && sent == std::vector{ w.image } && delivery (w.image)
         && delivery (w.image)->status == handoff_status::delivered
         && !delivery (other));
}

void
_reentrant (const profile &paths)
{
  workspace w (paths, "reentrant.db");
  auto s = std::make_unique<command_service> (w.store, w.events, w.workers);
  int observed = 0;
  std::vector<outcome> replies;
  s->observe (
      [&] (const auto &, const reply &)
        {
          s->observe ({});
          check (s->poll ());
          ++observed;
          s->submit ("set_rating", w.rate (3),
                     [&] (const reply &r) { replies.push_back (r.status); });
        });
  {
    gate held (w.workers);
    s->submit ("get_metadata", { { "image", w.image.value } },
               [&] (const reply &r)
                 {
                   replies.push_back (r.status);
                   s->cancel ();
                   check (s->poll ());
                 });
    s->cancel ();
    check (!s->poll ());
  }
  check (observed == 1 && read_facts (w.store, w.image).rating == 3
         && replies == std::vector{ outcome::canceled, outcome::completed });
  s->observe ([&] (const auto &, const auto &) { ++observed; });
  s->submit ("get_metadata", { { "image", w.image.value } },
             [&] (const reply &r)
               {
                 replies.push_back (r.status);
                 s.reset ();
               });
  w.fence ();
  check (!s->poll ());
  check (!s && replies.size () == 3 && replies.back () == outcome::completed
         && observed == 1);
}

void
_mixed (const profile &paths)
{
  workspace w (paths, "mixed.db");
  const auto output = paths.output / "mixed.pfm";
  int stores = 0;
  std::vector<outcome> replies;
  {
    command_service service (w.store, w.events, w.workers);
    service.add_destination ({ "local", false, [&] (const auto &)
                                 {
                                   ++stores;
                                   return handoff_status::delivered;
                                 } });
    service.submit ("export_images",
                    { { "images", list{ w.image.value } },
                      { "destination", "local" },
                      { "key", "mixed" },
                      { "out_path", output.string () } },
                    [&] (const reply &r) { replies.push_back (r.status); });
    w.fence ();
    check (std::filesystem::file_size (output) && replies.empty ());
  }
  auto store = catalog_store::read_only (w.store.file ());
  check (read_activity (store, w.image).exported && !stores
         && !find_handoff (store, "mixed/" + std::to_string (w.image.value))
         && replies == std::vector{ outcome::canceled });
}

void
_live_stop (const profile &paths)
{
  workspace w (paths, "live.db");
  std::optional<command_service> service;
  service.emplace (w.store, w.events, w.workers,
                   automation::service_options{ .live = [&] (auto)
                                                  {
                                                    service->stop ();
                                                    return std::nullopt;
                                                  } });
  const auto result
      = service->run ("remove_version", { { "image", w.image.value } });
  auto store = catalog_store::read_only (w.store.file ());
  check (result.status == outcome::canceled && find_version (store, w.image));
}

void
_nested_events (const profile &paths)
{
  workspace w (paths, "nested.db");
  int answers = 0;
  std::optional<command_service> service;
  automation::main_pump pump ([&] { return service->poll (); });
  service.emplace (w.store, w.events, w.workers,
                   automation::service_options{ .wake = pump.remote () });
  const auto submit = [&] (const char *name)
    {
      service->submit (name, { { "image", w.image.value } },
                       [&] (const reply &r)
                         {
                           if (r.status == outcome::completed)
                             ++answers;
                         });
    };
  const auto hook = w.events.subscribe (
      [&] (const auto &)
        {
          const auto previous = answers;
          if (!previous)
            submit ("get_image");
          g_main_context_iteration (nullptr, false);
          check (answers == previous);
        });
  for (int expected : { 1, 2 })
    {
      if (expected == 2)
        {
          submit ("get_metadata");
          w.fence ();
        }
      w.events.publish (catalog_change{ { w.image } });
      while (g_main_context_iteration (nullptr, false))
        {
        }
      check (answers == expected);
    }
}

void
_publication_failure ()
{
  edit_events events;
  int calls = 0, wakes = 0;
  bool publishing = false;
  const auto hook = events.subscribe (
      [&] (const auto &)
        {
          if (++calls == 2)
            throw std::runtime_error ("listener failed");
          events.wake_after_publication (
              [&]
                {
                  publishing = events.publishing ();
                  ++wakes;
                });
          events.publish (catalog_change{});
        });
  bool failed = false;
  try
    {
      events.publish (catalog_change{});
    }
  catch (const std::runtime_error &)
    {
      failed = true;
    }
  check (failed && calls == 2 && wakes == 1 && !publishing);
}

void
_close_pump ()
{
  int calls = 0;
  std::function<void ()> signal;
  std::optional<automation::main_pump> pump;
  pump.emplace (
      [&]
        {
          if (++calls == 1)
            {
              pump.reset ();
              signal ();
              g_main_context_iteration (nullptr, false);
            }
          return false;
        });
  signal = pump->remote ();
  signal ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  check (calls == 1);
}

void
_main_loop (const profile &paths)
{
  workspace w (paths, "loop.db");
  int turns = 0, replies = 0;
  std::function<void ()> signal;
  {
    std::optional<command_service> service;
    automation::main_pump pump (
        [&]
          {
            ++turns;
            return service->poll ();
          });
    signal = pump.remote ();
    service.emplace (w.store, w.events, w.workers,
                     automation::service_options{ .wake = signal });
    {
      gate held (w.workers);
      service->submit ("get_metadata", { { "image", w.image.value } },
                       [&] (const reply &r)
                         {
                           done (r);
                           ++replies;
                         });
      while (g_main_context_iteration (nullptr, false))
        {
        }
      check (!turns && !replies);
    }
    w.fence ();
    while (g_main_context_iteration (nullptr, false))
      {
      }
    check (turns == 1 && replies == 1);
    signal ();
  }
  signal ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  check (turns == 1 && replies == 1);
}
}
int
main ()
{
  profile paths;
  headless ();
  _waiting (paths);
  _destroy (paths);
  _prepared (paths);
  _published (paths);
  _notifications (paths);
  _stopped (paths);
  _stop_in_receiver (paths);
  _stop_before_render (paths);
  _during_store (paths);
  _reentrant (paths);
  _mixed (paths);
  _live_stop (paths);
  _nested_events (paths);
  _publication_failure ();
  _close_pump ();
  _main_loop (paths);
}
