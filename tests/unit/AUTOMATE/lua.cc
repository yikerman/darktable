/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fixture.h"
#include "session/lua/runtime.h"

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;
using automation::command_service;
using automation::lua_runtime;

static int
_run (std::vector<std::string> arguments)
{
  std::vector<char *> args;
  for (auto &text : arguments)
    args.push_back (text.data ());
  args.push_back (nullptr);
  pid_t pid;
  if (posix_spawn (&pid, args[0], nullptr, nullptr, args.data (), environ))
    throw std::runtime_error ("cannot start");
  int status;
  if (waitpid (pid, &status, 0) != pid || !WIFEXITED (status))
    throw std::runtime_error ("abnormal exit");
  return WEXITSTATUS (status);
}

// a fresh process without a display does the work. an ordinary caller checks
// it.
static void
_script (const profile &paths)
{
  const auto photo = paths.home / "one.tif";
  write_chart (photo, 1, false);
  catalog_store store (paths.database);
  check (_run ({ DT_CLI_PATH, "--lua", paths.database.string (), DT_SCRIPT,
                 photo.string (), paths.output.string () })
         == 0);

  edit_events events;
  work_queue workers;
  command_service service (store, events, workers);
  const auto images = done (service.run ("list_images", {})).body;
  check (integer (at (images, "total")) == 2);
  const auto id = integer (at (at (at (images, "images"), 0), "id"));
  const auto direct = paths.output / "direct.tif";
  done (service.run ("export_images", { { "images", list{ id } },
                                        { "out_path", direct.string () },
                                        { "depth", "f32" } }));
  const auto expected = pinned_source::read (direct).value ().id ();
  for (const auto &name :
       { std::string ("script-one"), "script-" + std::to_string (id),
         std::string ("script-2") })
    check (pinned_source::read (paths.output / (name + ".tif")).value ().id ()
               == expected,
           name);
  check (read_facts (store, version_id{ id }).rating == 5);
  check (_run ({ DT_CLI_PATH, "--command", paths.database.string (),
                 "set_rating", R"({"images":[1],"rating":9})" })
         == 1);
  check (_run ({ DT_CLI_PATH, "--command", paths.database.string (),
                 "set_rating", R"({"images":[1],"rating":3})" })
         == 0);
  check (read_facts (store, version_id{ 1 }).rating == 3);
}

struct session
{
  catalog_store store;
  edit_events events;
  work_queue workers;
  command_service service{ store, events, workers };
  std::vector<std::string> errors;
  std::optional<lua_runtime> lua;

  explicit session (const profile &paths) : store (paths.database)
  {
    lua.emplace (service, events,
                 automation::lua_options{
                     .message = [this] (auto kind, const std::string &text)
                       {
                         if (kind == automation::message_kind::error)
                           errors.push_back (text);
                       } });
  }

  std::pair<bool, std::string>
  run (const std::string &code)
  {
    std::optional<std::pair<bool, std::string>> result;
    lua->run_string (code,
                     [&] (bool ok, const std::string &text)
                       {
                         check (!result);
                         result = { ok, text };
                       });
    lua->finish ();
    return result.value ();
  }
};

static void
_turns (session &s)
{
  check (s.run ("return 6 * 7") == std::pair (true, std::string ("42")));
  check (s.run ("return") == std::pair (true, std::string ()));
  check (!s.run ("return )").first && !s.run ("error('no')").first);
  check (!s.run ("return setmetatable({}, {__tostring = error})").first
         == false);

  // an event arrives after the turn that caused it. a command from the handler
  // sees the saved revision, and cannot act on the one before.
  const auto [ok, order] = s.run (R"(
    log = {}
    local photo = darktable.database[1]
    local before = photo:pinned()
    darktable.register_event("t", "darkroom-image-history-changed", function(event, image)
      log[#log + 1] = "event"
      if #log > 2 then return end
      local late = darktable.request("change_edit", { image = before, changes = {{ operation = "exposure" }} })
      log[#log + 1] = late.status
    end)
    photo:change {{ operation = "exposure" }}
    log[#log + 1] = "after"
    darktable.control.sleep(20)
    darktable.destroy_event("t", "darkroom-image-history-changed")
    return table.concat(log, " ")
  )");
  check (ok && order == "after event conflict", order);

  // scripts share the thread. a sleeping one does not delay another.
  check (s.run (R"(
    local seen = {}
    darktable.control.dispatch(function(x) seen[#seen + 1] = x end, "other")
    darktable.control.sleep(20)
    seen[#seen + 1] = darktable.control.execute("exit 3") >> 8
    return table.concat(seen, " ")
  )")
             .second
         == "other 3");

  // Lua cannot suspend here, so the command completes in place
  check (s.run (R"(
    local sizes = {}
    table.sort({ 2, 1 }, function(a, b)
      sizes[1] = darktable.command("image_stats", { photo = 1 }).width
      return a < b
    end)
    return sizes[1]
  )")
             .second
         == "5");
  check (s.run (R"(
    local dt = darktable
    dt.preferences.register("my script", "a=b", "float", "", "", 1.5)
    assert(dt.preferences.read("my script", "a=b", "float") == 1.5)
    dt.preferences.write("my script", "a=b", "float", 0.1)
    assert(dt.preferences.get_keys()[1] == "lua/my script/a=b")
    return dt.preferences.read("my script", "a=b", "float")
  )")
             .second
         == "0.1");
}

static void
_storage (session &s)
{
  const auto [ok, text] = s.run (R"(
    local dt = darktable
    calls, final, seen = 0, 0, {}
    dt.register_event("t", "intermediate-export-image", function(e, image, path, format, storage)
      seen[#seen + 1] = storage.plugin_name .. " " .. format.plugin_name
    end)
    dt.register_storage("press", "print shop", function(storage, image, format, path, n, total, high, extra)
      calls = calls + 1
      extra.names = (extra.names or "") .. image.filename
      assert(io.open(path)):close()
      if lose then error("the line dropped") end
      return not refuse
    end, function(storage, files, extra)
      final = final + 1
      names = extra.names
    end, function(storage, format) return format.plugin_name == "png" end,
    function(storage, format, images, high, extra) return { images[1] } end)
    local all = { images = { dt.database[1], dt.database[2] }, destination = "press", key = "k", format = "png" }
    lose = true
    local first = dt.request("export_images", all)
    lose = false
    local second = dt.request("export_images", all)
    local ok, raised = pcall(dt.command, "export_images", all)
    assert(not ok and raised.status == "unknown")
    local wrong = dt.request("export_images", { images = { 1 }, destination = "press", format = "tiff" })
    all.key = "fine"
    local fine = dt.command("export_images", all)
    assert(#fine.items == 1 and names == "one.tif" and #seen == 2 and seen[1] == "press png")
    return table.concat({ first.status, second.status, calls, final, wrong.status,
                          #dt.command("list_deliveries") }, " ")
  )");
  check (ok && text == "unknown unknown 2 4 invalid 1", text);
  const auto record = unresolved_handoffs (s.store);
  check (record.size () == 1 && record[0].request.key == "k/1"
         && record[0].status == handoff_status::unknown);
}

static void
_replace_storage (session &s)
{
  const auto [ok, text] = s.run (R"(
    local dt, calls = darktable, {}
    dt.register_storage("swap", "original", function(_, _, _, path, n, total)
      assert(n == 1 and total == 2)
      calls[#calls + 1] = "original"
      dt.destroy_storage("swap")
      dt.register_storage("swap", "replacement", function()
        calls[#calls + 1] = "replacement"
        return true
      end, function() calls[#calls + 1] = "end" end)
      assert(io.open(path)):close()
      return true
    end, function() calls[#calls + 1] = "stale" end)
    local batch = dt.request("export_images", {
      images = { 1, 2 }, destination = "swap", key = "original", format = "png" })
    assert(batch.status == "failed" and batch.result.items[1].delivery == "delivered")
    assert(not batch.result.items[2].delivery and #calls == 1)
    dt.command("export_images", {
      images = { 2 }, destination = "swap", key = "replacement", format = "png" })
    return table.concat(calls, " ")
  )");
  check (ok && text == "original replacement end", text);
}

static void
_ending (session &s)
{
  // shutdown answers a suspended script once and runs the exit handler
  std::vector<std::string> answers;
  check (s.run ("darktable.register_event('t', 'exit', function() final = "
                "darktable.control.ending; error('exit ran') end)")
             .first);
  s.lua->run_string ("darktable.control.sleep(60000)",
                     [&] (bool ok, const std::string &text)
                       {
                         check (!ok);
                         answers.push_back (text);
                       });
  s.lua->poll ();
  check (answers.empty ());
  s.errors.clear ();
  s.lua.reset ();
  check (answers.size () == 1 && s.errors.size () == 1
         && s.errors[0].find ("exit ran") != std::string::npos);
  // the storage went with its interpreter
  check (s.service
             .run ("export_images",
                   { { "images", list{ 1 } }, { "destination", "press" } })
             .status
         == outcome::unavailable);
}

int
main ()
{
  try
    {
      const profile paths;
      headless ();
      _script (paths);
      session s (paths);
      _turns (s);
      _storage (s);
      _replace_storage (s);
      _ending (s);
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "%s\n", error.what ());
      return 1;
    }
}
