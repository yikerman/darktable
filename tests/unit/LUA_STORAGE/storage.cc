/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/pump.h"
#include "session/lua/runtime.h"
#include "session/prepare_import.h"
#include "tests/unit/AUTOMATE/fixture.h"

#include <fstream>
#include <semaphore>

using namespace dt;
using namespace dt::cases;
using namespace dt::automation;
using namespace std::chrono_literals;

namespace
{
struct workspace
{
  const profile &paths;
  catalog_store store;
  edit_events events;
  work_queue workers;
  const std::thread::id owner = std::this_thread::get_id ();
  main_pump pump{ [this] { return lua.poll (); } };
  command_service service{
    store, events, workers, { .wake = pump.remote () }
  };
  std::vector<std::string> log, errors;
  lua_runtime lua;

  explicit workspace (const profile &paths)
      : paths (paths), store (paths.database),
        lua (service, events,
             { .config_dir = paths.home,
               .data_dir = paths.home,
               .message = [this] (message_kind kind, const std::string &text)
                 {
                   on_owner ();
                   (kind == message_kind::error ? errors : log)
                       .push_back (text);
                 } })
  {
    for (int i : { 1, 2 })
      {
        const auto file = paths.home / (std::to_string (i) + ".tif");
        write_flat (file, i * .25f);
        check (
            import_photos (store, events, std::array{ prepare_import (file) })
                .front ()
                .value
            == i);
      }
    lua.finish ();
    run ("dt = darktable; dir = dt.configuration.config_dir");
    run (R"(
      function gate(stage)
        dt.print_log(stage)
        local until_at = os.clock() + 4
        repeat
          local file = io.open(dir .. "/" .. stage)
          if file then file:close() return end
        until os.clock() > until_at
        error("the owner could not respond during " .. stage)
      end
    )");
  }

  void
  on_owner () const
  {
    check (owner == std::this_thread::get_id ());
  }

  std::string
  run (const std::string &code)
  {
    std::optional<std::string> answer;
    lua.run_string (code,
                    [&] (bool ok, const std::string &text)
                      {
                        on_owner ();
                        check (ok && !answer, text);
                        answer = text;
                      });
    lua.finish ();
    return answer.value ();
  }

  handoff_record
  receipt (const std::string &key, int id = 1)
  {
    auto reader = catalog_store::read_only (paths.database);
    return find_handoff (reader, key + "/" + std::to_string (id)).value ();
  }

  void
  release (const std::string &name)
  {
    std::ofstream file (paths.home / name);
    check (file.good ());
  }
};

void
wait (auto ready)
{
  const auto until = std::chrono::steady_clock::now () + 10s;
  while (!ready ())
    {
      check (std::chrono::steady_clock::now () < until, "missing owner wake");
      g_main_context_iteration (nullptr, false);
      std::this_thread::sleep_for (200us);
    }
}

record
request (std::string destination, std::string key, int id = 1)
{
  return { { "images", list{ std::int64_t (id) } },
           { "format", "png" },
           { "destination", std::move (destination) },
           { "key", std::move (key) } };
}

// only an independent main loop turn can release each non-yielding callback
void
heartbeat (workspace &w)
{
  w.run (R"(
    dt.register_event("event", "intermediate-export-image", function(_,image)
      log[#log+1] = "event" .. image.id
    end)
    dt.register_storage("press", "print shop", function(_,image,format,path,n,total,high,extra)
      gate("store")
      assert(extra == original and image == extra.image)
      assert(io.open(path)):close()
      assert(image.filename == "1.tif")
      assert(dt.command("image_stats",{photo=image.id}).width == 4)
      log[#log+1] = "store"
      extra.path = path
    end, function(_,files,extra)
      gate("end")
      assert(extra == original and files[extra.image] == extra.path)
      assert(io.open(extra.path)):close()
      log[#log+1] = "end"
    end, function(_, format)
      gate("supports")
      return format.plugin_name == "png"
    end, function(_, format, images, high, extra)
      gate("begin")
      extra.image = images[1]
      original = extra
      log = {}
      return images
    end)
  )");
  std::optional<reply> result;
  w.service.submit ("export_images", request ("press", "heartbeat"),
                    [&] (const reply &r)
                      {
                        w.on_owner ();
                        check (!result);
                        result = r;
                      });
  std::size_t turn = 0;
  for (const std::string stage : { "supports", "begin", "store", "end" })
    {
      wait ([&] { return result || w.log.size () > turn; });
      check (!result && w.log.at (turn++) == stage, stage);
      if (stage == "store")
        check (w.receipt ("heartbeat").status == handoff_status::unknown);
      w.release (stage);
    }
  wait ([&] { return bool (result); });
  done (*result);
  check (w.receipt ("heartbeat").status == handoff_status::delivered);
  check (w.run ("dt.destroy_event('event','intermediate-export-image'); "
                "return table.concat(log, ' ')")
         == "event1 store end");
  w.log.clear ();
}

void
nested (workspace &w)
{
  w.run (R"(
    dt.register_storage("inner", "inner", function(_, image)
      assert(dt.command("image_stats", {photo = image.id}).width == 4)
      return true
    end)
    dt.register_storage("outer", "outer", function(_, image, format, path)
      assert(io.open(path)):close()
      dt.command("export_images", {images={image.id}, format="png",
                 destination="inner", key="inner"})
      assert(io.open(path)):close()
    end)
  )");
  w.run (R"(
    dt.register_storage("yield", "yield", function()
      local other = false
      dt.control.dispatch(function() other = true end)
      coroutine.yield()
      assert(other)
    end)
  )");
  done (w.service.run ("export_images", request ("yield", "yield")));
  done (w.service.run ("export_images", request ("outer", "outer")));
  check (w.receipt ("inner").status == handoff_status::delivered);
  check (w.run (R"(
    local n=0
    table.sort({2,1}, function(a,b)
      assert(not coroutine.isyieldable())
      dt.command("export_images",{images={2},format="png",destination="inner",key="sort"})
      dt.command("export_images",{images={2},format="png",destination="yield",key="sorted_yield"})
      n=n+1
      return a<b
    end)
    return n
  )") == "1");
  check (w.receipt ("sort", 2).status == handoff_status::delivered);
  check (w.receipt ("sorted_yield", 2).status == handoff_status::delivered);
}

void
overlap (workspace &w)
{
  w.run (R"(
    ended = {}
    dt.register_storage("same", "overlap", function(_,image,format,path,n,total,high,extra)
      assert(extra.image == image)
      assert(io.open(path)):close()
      extra.sent = true
    end, function(_,files,extra)
      assert(extra.sent and files[extra.image])
      ended[extra.image.id] = true
    end, nil, function(_,format,images,high,extra)
      assert(not extra.image)
      extra.image = images[1]
      dt.print_log("prepared")
      return images
    end)
  )");
  std::binary_semaphore resume{ 0 };
  auto held = w.workers.submit ([&] (std::stop_token) { resume.acquire (); });
  int answers = 0;
  for (int id : { 1, 2 })
    w.service.submit ("export_images", request ("same", "shared", id),
                      [&] (const reply &r)
                        {
                          done (r);
                          ++answers;
                        });
  wait ([&] { return w.log.size () == 2; });
  check (answers == 0);
  resume.release ();
  held->get ();
  wait ([&] { return answers == 2; });
  check (w.receipt ("shared").status == handoff_status::delivered
         && w.receipt ("shared", 2).status == handoff_status::delivered);
  check (w.run ("return ended[1] and ended[2]") == "true");
  w.log.clear ();
}

void
errors (workspace &w)
{
  w.run (R"(
    calls = 0
    dt.register_storage("failure","failure",function(_, image, format, path, n, total, high, extra)
      calls = calls+1
      assert(not extra.previous)
      extra.previous = true
      if mode=="lost" then error("lost acknowledgment") end
      if mode=="refused" then return false end
    end, function()
      if mode=="finalizer" then error("cannot finalize") end
    end)
    mode = "lost"
  )");
  for (int i = 0; i < 2; ++i)
    check (w.service.run ("export_images", request ("failure", "lost")).status
           == outcome::unknown);
  check (w.receipt ("lost").status == handoff_status::unknown
         && w.receipt ("lost").attempt == 1);
  check (w.run ("mode='refused'; return calls") == "1");
  check (w.service.run ("export_images", request ("failure", "retry")).status
         == outcome::failed);
  check (w.receipt ("retry").status == handoff_status::undelivered);
  w.run ("mode='finalizer'");
  check (w.service.run ("export_images", request ("failure", "retry")).status
         == outcome::failed);
  check (w.receipt ("retry").status == handoff_status::delivered
         && w.receipt ("retry").attempt == 2);
  w.run ("mode=nil");
  done (w.service.run ("export_images", request ("failure", "retry", 2)));
  check (w.run ("return calls") == "4");
  check (w.errors.size () == 2);
  w.errors.clear ();
}

void
queued (workspace &w)
{
  int replacements = 0;
  for (const std::string stage : { "revoke", "cancel" })
    {
      w.run ("dt.register_storage('" + stage
             + "','held',function() error('unexpected store') end)");
      w.lua.run_string ("gate('" + stage + "')");
      wait ([&] { return !w.log.empty (); });
      check (w.log.front () == stage);
      w.log.clear ();
      std::optional<reply> result;
      w.service.submit ("export_images", request (stage, stage),
                        [&] (const reply &r)
                          {
                            check (!result);
                            result = r;
                          });
      w.workers.submit ([] (std::stop_token) {})->get ();
      w.service.poll ();
      check (!result && w.receipt (stage).status == handoff_status::unknown);
      if (stage == "revoke")
        {
          w.service.remove_destination (stage);
          w.service.add_destination ({ stage, false, [&] (const auto &)
                                         {
                                           ++replacements;
                                           return handoff_status::delivered;
                                         } });
        }
      else
        w.service.cancel ();
      w.release (stage);
      wait ([&] { return bool (result); });
      check (w.receipt (stage).status == handoff_status::undelivered);
      check (w.errors.empty () && replacements == 0);
    }
  w.lua.finish ();
}

void
withdraw_during_event (workspace &w)
{
  const auto result = w.run (R"(
    local old, new = 0,0
    dt.register_storage("event","old",function() old=old+1 end)
    dt.register_event("withdraw", "intermediate-export-image", function()
      dt.destroy_storage("event")
      dt.register_storage("event","new",function() new=new+1 end)
    end)
    local r = dt.request("export_images",{destination="event",key="withdraw",
                         images={1},format="png"})
    dt.destroy_event("withdraw","intermediate-export-image")
    return table.concat({old,new,r.status}, " ")
  )");
  check (result == "0 0 failed", result);
  check (w.receipt ("withdraw").status == handoff_status::undelivered);
}

void
self_removal (workspace &w)
{
  const auto result = w.run (R"(
    local results = {}
    for _, stage in ipairs({"supports","begin","store","end"}) do
      local name = "self_" .. stage
      local passed, replacements = 0,0
      local function check(which)
        passed = passed + 1
        if stage == which then
          dt.destroy_storage(name)
          dt.register_storage(name,"new",function() replacements=replacements+1 end)
        end
      end
      dt.register_storage(name,"old",
        function() check("store") return true end,
        function() check("end") end,
        function() check("supports") return true end,
        function(_,_,images) check("begin") return images end)
      local reply = dt.request("export_images",{destination=name,key=name,
                              images={1},format="png"})
      assert(replacements == 0)
      results[#results+1]=reply.status..passed
    end
    return table.concat(results," ")
  )");
  check (result == "unavailable1 unavailable2 completed3 completed4", result);
  check (w.receipt ("self_store").status == handoff_status::delivered);
  check (w.receipt ("self_end").status == handoff_status::delivered);
}

void
close_during_publication (const profile &paths)
{
  catalog_store store (paths.home / "publication.db");
  edit_events events;
  work_queue workers;
  command_service service (store, events, workers);
  std::optional<lua_runtime> runtime;
  int answered = 0;
  runtime.emplace (service, events);
  runtime->run_string ("darktable.control.sleep(60000)",
                       [&] (bool ok, const auto &)
                         {
                           check (!ok);
                           ++answered;
                         });
  auto observer
      = events.subscribe ([&] (const edit_event &) { runtime.reset (); });
  events.publish (catalog_change{});
  check (!runtime && answered == 1);
}

void
closing (workspace &w)
{
  w.run (R"(
    dt.register_event("close","exit",function()
      assert(dt.control.ending)
      assert(not pcall(dt.control.dispatch, function() error("late work") end))
      assert(not pcall(dt.control.execute, "exit 0"))
      local status = dt.request("set_rating",{images={1},rating=4}).status
      dt.print_log("exit " .. status)
    end)
    dt.register_storage("unsent","unsent",function() error("never entered") end)
    dt.register_event("hold", "intermediate-export-image",function(_,_,_,_,storage)
      if storage.plugin_name=="unsent" then
        dt.print_log("preparing")
        dt.control.sleep(60000)
      end
    end)
    dt.register_storage("blocked","blocked",function()
       dt.print_log("entered")
       while true do end
    end)
  )");
  std::optional<reply> unsent;
  w.service.submit ("export_images", request ("unsent", "unsent"),
                    [&] (const auto &reply)
                      {
                        check (!unsent);
                        unsent = reply;
                      });
  wait ([&] { return !w.log.empty (); });
  check (w.log.front () == "preparing" && !unsent);
  w.log.clear ();
  int replies = 0;
  w.lua.run_string (
      "dt.control.sleep(60000)",
      [&] (bool ok, const std::string &text)
        {
          check (!ok && text.find ("closing") != std::string::npos);
          ++replies;
          w.lua.run_string (
              "return 42",
              [&] (bool more, const std::string &next)
                {
                  check (!more && next.find ("closing") != std::string::npos);
                  ++replies;
                });
        });
  std::optional<reply> result;
  w.service.submit ("export_images", request ("blocked", "entered"),
                    [&] (const auto &r)
                      {
                        check (!result);
                        result = r;
                      });
  wait ([&] { return !w.log.empty (); });
  check (w.log.front () == "entered" && !result);
  w.lua.stop ();
  w.lua.stop ();
  wait ([&] { return result && unsent && !w.lua.poll (); });
  check (w.receipt ("unsent").status == handoff_status::undelivered);
  check (replies == 2 && result->status == outcome::unknown);
  check (w.receipt ("entered").status == handoff_status::unknown);
  check (w.log == std::vector<std::string>{ "entered", "exit canceled" });
  check (read_facts (w.store, version_id{ 1 }).rating == 1);
  done (w.service.run ("set_rating",
                       { { "images", list{ 1 } }, { "rating", 2 } }));
  check (read_facts (w.store, version_id{ 1 }).rating == 2);
}
}

int
main ()
{
  const profile paths;
  headless ();
  workspace w (paths);
  heartbeat (w);
  nested (w);
  overlap (w);
  errors (w);
  withdraw_during_event (w);
  self_removal (w);
  queued (w);
  closing (w);
  close_during_publication (paths);
}
