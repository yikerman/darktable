/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "session/prepare_import.h"
#include "tests/unit/AUTOMATE/fixture.h"

#include <algorithm>
#include <semaphore>

using namespace dt;
using namespace dt::cases;
using automation::command_service;
namespace fs = std::filesystem;

namespace
{
struct workspace
{
  const profile &paths;
  catalog_store store;
  edit_events events;
  work_queue workers;
  version_id first, second;

  explicit workspace (const profile &p) : paths (p), store (p.database)
  {
    const auto add = [&] (const char *name, float level)
      {
        const auto path = p.home / name;
        write_flat (path, level);
        return import_photos (store, events,
                              std::array{ prepare_import (path) })
            .front ();
      };
    first = add ("a.tif", .25f);
    second = add ("b.tif", .75f);
  }

  record
  request (const std::string &key) const
  {
    return { { "images", list{ first.value } },
             { "format", "pfm" },
             { "destination", "local" },
             { "key", key } };
  }

  std::optional<handoff_record>
  receipt (const std::string &key, version_id id) const
  {
    auto reader = catalog_store::read_only (paths.database);
    return find_handoff (reader, key + "/" + std::to_string (id.value));
  }

  void
  fence ()
  {
    workers.submit ([] (std::stop_token) {})->get ();
  }
};

void
_replace (command_service &service, std::string &trace)
{
  service.remove_destination ("local");
  service.add_destination ({ "local", false,
                             [&] (const auto &)
                               {
                                 trace += " new-store";
                                 return handoff_status::delivered;
                               },
                             [&] (auto)
                               {
                                 trace += " new-supports";
                                 return true;
                               },
                             [&] (const auto &, auto, const auto &ids)
                               {
                                 trace += " new-begin";
                                 return ids;
                               },
                             [&] (const auto &, const auto &)
                               { trace += " new-end"; } });
}

void
_queued (workspace &w, bool replace)
{
  const std::string key = replace ? "replace" : "remove";
  const auto path = w.paths.output / (key + ".pfm");
  auto request = w.request (key);
  request["out_path"] = path.string ();
  std::string trace;
  std::vector<reply> answers;
  command_service service (w.store, w.events, w.workers);
  service.add_destination ({ "local",
                             false,
                             [&] (const auto &)
                               {
                                 trace += " store";
                                 return handoff_status::delivered;
                               },
                             {},
                             [&] (const auto &, auto, const auto &ids)
                               {
                                 trace += "begin";
                                 return ids;
                               },
                             [&] (const auto &, const auto &)
                               { trace += " end"; } });

  std::binary_semaphore entered{ 0 }, release{ 0 };
  auto blocker = w.workers.submit (
      [&] (std::stop_token)
        {
          entered.release ();
          release.acquire ();
        });
  entered.acquire ();
  service.submit ("export_images", request,
                  [&] (const reply &r) { answers.push_back (r); });
  if (replace)
    _replace (service, trace);
  else
    service.remove_destination ("local");
  release.release ();
  blocker->get ();
  w.fence ();
  check (answers.empty () && fs::file_size (path));
  check (!service.poll () && answers.size () == 1);
  check (trace == "begin" && answers.front ().status == outcome::failed,
         trace);
  const auto &item = at (at (answers.front ().body, "items"), 0);
  check (text (at (item, "file")) == "delivered"
         && text (at (item, "message")) == "the destination was removed"
         && !item.as<record> ()->contains ("delivery"));
  check (!w.receipt (key, w.first));
  auto reader = catalog_store::read_only (w.paths.database);
  check (read_activity (reader, w.first).exported.has_value ());
}

void
_prepare (workspace &w)
{
  for (const std::string point : { "supports", "begin", "capture", "cancel" })
    {
      const auto path = w.paths.output / (point + ".pfm");
      auto request = w.request (point);
      request["out_path"] = path.string ();
      std::string trace;
      command_service service (
          w.store, w.events, w.workers,
          { .live
            = [&] (version_id) -> std::optional<automation::live_document>
              {
                trace += " capture";
                _replace (service, trace);
                if (point == "cancel")
                  service.cancel ();
                return {};
              } });
      service.add_destination ({ "local", false,
                                 [&] (const auto &)
                                   {
                                     trace += " store";
                                     return handoff_status::delivered;
                                   },
                                 [&] (auto)
                                   {
                                     trace = "supports";
                                     if (point == "supports")
                                       _replace (service, trace);
                                     return true;
                                   },
                                 [&] (const auto &, auto, const auto &ids)
                                   {
                                     trace += " begin";
                                     if (point == "begin")
                                       _replace (service, trace);
                                     return ids;
                                   },
                                 [&] (const auto &, const auto &)
                                   { trace += " end"; } });
      const auto result = service.run ("export_images", request);
      check (result.status
                 == (point == "cancel" ? outcome::canceled
                                       : outcome::unavailable),
             result.message);
      check (trace
                 == (point == "supports" ? "supports"
                     : point == "begin"  ? "supports begin"
                                         : "supports begin capture"),
             trace);
      check (!service.poll () && !fs::exists (path)
             && !w.receipt (point, w.first));
    }
}

void
_nested (workspace &w)
{
  std::string trace;
  std::vector<outcome> replies;
  fs::path scratch;
  command_service service (w.store, w.events, w.workers);
  auto token = std::make_shared<int> ();
  const std::weak_ptr<int> active = token;
  service.add_destination (
      { "local",
        false,
        [&, held = std::move (token)] (const automation::delivered_file &file)
          {
            trace += " store";
            check (file.batch == "pair" && file.version == w.second
                   && file.index == 1 && file.total == 2);
            scratch = file.output.path;
            const auto pending = w.receipt ("pair", w.second);
            check (pending && pending->status == handoff_status::unknown
                   && pending->attempt == 1
                   && pending->request.destination == "local");
            _replace (service, trace);
            // another completed job still names this registration while this
            // call keeps the removed callback alive
            check (service.poll ()
                   && replies == std::vector{ outcome::failed });
            check (held && !active.expired () && fs::file_size (scratch)
                   && file.batch == "pair");
            return handoff_status::delivered;
          },
        {},
        [&] (const auto &, auto, auto ids)
          {
            trace += " begin";
            std::ranges::reverse (ids);
            return ids;
          },
        [&] (const auto &, const auto &) { trace += " end"; } });

  auto pair = w.request ("pair");
  pair["images"] = list{ w.first.value, w.second.value };
  const auto receive = [&] (const reply &r) { replies.push_back (r.status); };
  service.submit ("export_images", pair, receive);
  service.submit ("export_images", w.request ("nested"), receive);
  w.fence ();
  check (!service.poll ());
  check (trace == " begin begin store", trace);
  check (replies == std::vector{ outcome::failed, outcome::failed });
  check (active.expired () && !fs::exists (scratch));
  check (w.receipt ("pair", w.second).value ().status
         == handoff_status::delivered);
  check (!w.receipt ("pair", w.first) && !w.receipt ("nested", w.first));
  done (service.run ("export_images", w.request ("new")));
  check (trace
             == " begin begin store new-supports new-begin new-store new-end",
         trace);
}

void
_interrupted (workspace &w, bool cancel)
{
  const std::string key = cancel ? "retry-stop" : "retry-remove";
  const auto request = w.request (key);
  std::vector<reply> answers;
  int calls = 0;
  command_service service (w.store, w.events, w.workers);
  service.add_destination ({ "local", true, [&] (const auto &)
                               {
                                 ++calls;
                                 return handoff_status::unknown;
                               } });
  check (service.run ("export_images", request).status == outcome::unknown);
  service.submit ("export_images", request,
                  [&] (const reply &r) { answers.push_back (r); });
  w.fence ();
  if (cancel)
    service.cancel ();
  else
    service.remove_destination ("local");
  check (!service.poll () && answers.size () == 1 && calls == 1);
  const auto receipt = w.receipt (key, w.first).value ();
  check (receipt.status == handoff_status::unknown && receipt.attempt == 1);
  check (answers.front ().status == outcome::unknown,
         answers.front ().message);
  check (text (at (at (at (answers.front ().body, "items"), 0), "delivery"))
         == "unknown");
}

void
_retry (workspace &w, bool refused, bool before, bool after)
{
  const auto key = std::string (refused ? "refused" : "lost")
                   + (before ? "-yes" : "-no") + (after ? "-yes" : "-no");
  const auto request = w.request (key);
  std::string trace;
  command_service service (w.store, w.events, w.workers);
  service.add_destination (
      { "local",
        before,
        [&] (const auto &)
          {
            trace += "old";
            service.remove_destination ("local");
            if (refused)
              return handoff_status::undelivered;
            throw std::runtime_error ("lost acknowledgement");
          },
        {},
        {},
        [&] (const auto &, const auto &) { trace += " old-end"; } });
  const auto first = service.run ("export_images", request);
  check (first.status == (refused ? outcome::failed : outcome::unknown));
  const auto prior = w.receipt (key, w.first).value ();
  check (
      prior.status
          == (refused ? handoff_status::undelivered : handoff_status::unknown)
      && prior.attempt == 1 && prior.deduplicated == before);
  const bool retry = refused || (before && after);
  service.add_destination ({ "local",
                             after,
                             [&] (const auto &)
                               {
                                 trace += " retry";
                                 return handoff_status::delivered;
                               },
                             {},
                             {},
                             [&] (const auto &batch, const auto &items)
                               {
                                 _replace (service, trace);
                                 check (batch == key && items.size () == 1
                                        && items.front ().version == w.first);
                                 trace += " end";
                               } });
  const auto second = service.run ("export_images", request);
  check (second.status == (retry ? outcome::completed : outcome::unknown));
  const auto final = w.receipt (key, w.first).value ();
  check (trace == (retry ? "old retry end" : "old end"), trace);
  check (
      final.request == prior.request && final.attempt == (retry ? 2u : 1u)
      && final.status
             == (retry ? handoff_status::delivered : handoff_status::unknown));
  check (!service.poll ());
}
}

int
main ()
{
  profile paths;
  headless ();
  workspace w (paths);
  _queued (w, true);
  _queued (w, false);
  _prepare (w);
  _nested (w);
  _interrupted (w, false);
  _interrupted (w, true);
  _retry (w, true, false, false);
  for (const bool before : { false, true })
    for (const bool after : { false, true })
      _retry (w, false, before, after);
}
