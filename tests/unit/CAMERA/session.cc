/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/device.h"
#include "session/camera.hpp"
#include "tests/unit/CAMERA/device.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::camera;
using namespace dt::camera::test;
using namespace std::chrono_literals;

static void
_require (bool success,
          std::source_location site = std::source_location::current ())
{
  if (!success)
    throw std::logic_error (
        std::format ("test failed at line {}", site.line ()));
}

template <typename T>
static bool
_rejects (auto call)
{
  try
    {
      call ();
    }
  catch (const T &)
    {
      return true;
    }
  return false;
}

static void
_frames (const cases::profile &paths)
{
  const auto monitor
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 });
  work_queue queue (2);
  auto data = std::make_shared<state> ();
  controller link (paths.database, queue, monitor, simulated (data));
  auto wait = [&] (auto ready)
    {
      const auto end = std::chrono::steady_clock::now () + 3s;
      do
        {
          auto r = link.poll ();
          _require (r.error.empty ());
          if (ready (r))
            return;
          std::this_thread::sleep_for (1ms);
        }
      while (std::chrono::steady_clock::now () < end);
      throw std::runtime_error ("camera timed out");
    };
  const auto connect = [&]
    {
      link.connect (where, { paths.output, "preview" });
      wait ([] (const report &r) { return bool (r.opened); });
      link.live (true);
    };
  data->stall = true;
  connect ();
  wait ([&] (const report &) { return data->frames == 1; });
  _require (data->entered.try_acquire_for (1s));
  link.disconnect ();
  connect ();
  const auto new_frame = [] (const report &r)
    {
      if (!r.image)
        return false;
      _require (r.image->pixels (0, 0, 0) == 0.f
                && r.image->pixels (0, 0, 3) == 1.f);
      _require (r.image->scope
                && r.image->scope->codes.bounds ()
                       == r.image->pixels.bounds ());
      device_stats stats{ backend::cpu };
      device_chain chain (stats, memory_budget{ 1 << 20 }, {});
      const auto histogram = input_histogram (chain, r.image->scope->codes);
      // the delivery transfer can round just below one before binning
      _require (histogram.at (0, 0) == 2
                && histogram.at (1, 254) + histogram.at (1, 255) == 1);
      return true;
    };
  wait (new_frame);
  data->proceed.release ();
  wait (new_frame);
  _require (data->closed == 1);
  data->stall = true;
  wait ([&] (const report &) { return data->entered.try_acquire (); });
  link.leave ();
  data->proceed.release ();
  // immediately poll as a new visitor while the old preview is in flight
  wait (
      [&] (const report &r)
        {
          _require (!r.image && !r.streaming);
          return !link.busy () && !data->finder;
        });
  _require (link.connected ());
  link.live (true);
  wait (new_frame);
  link.live (false);
  wait ([] (const report &r) { return r.streaming && !*r.streaming; });
  link.list ();
  wait ([] (const report &r) { return r.files && r.files->size () == 3; });
  link.disconnect ();
  queue.drain ();
  _require (data->closed == 2);
}

static void
_destinations (const cases::profile &paths)
{
  catalog_store store (paths.home / "shoots.db");
  auto source = std::make_shared<state> ();
  destination target{ paths.output, "studio",
                      "$(YEAR)$(MONTH)$(DAY)_$(SEQUENCE).$(FILE_EXTENSION)" };
  target.defaults.base_pattern = (paths.output / "$(JOBCODE)").string ();
  target.defaults.environment.time = "2026-01-02T03:04:05Z";
  target.defaults.subdirectory = "work/$(YEAR)$(MONTH)$(DAY)_$(JOBCODE)";
  target.defaults.metadata["jobcode"] = "stale";
  session shots (where, simulated (source).connect (where, {}), target);
  const auto studio = paths.output / "studio/work/20260102_studio";
  _require (!std::filesystem::exists (studio));
  std::filesystem::create_directories (studio);
  std::ofstream (studio / "20260102_0001.ppm") << "occupied";
  const auto first = shots.receive (store, { "/DCIM", "other.ppm" }, {});
  _require (first.path == studio / "20260102_0002.ppm");
  _require (first.version
            && read_facts (store, *first.version).metadata.at ("jobcode")
                   == "studio");
  std::filesystem::rename (studio / "20260102_0001.ppm",
                           paths.home / "occupied");
  shots.start (target);
  target.jobcode = "field";
  std::stop_source stop;
  stop.request_stop ();
  _require (_rejects<job_canceled> (
      [&] { shots.start (target, stop.get_token ()); }));
  auto unsafe = target;
  unsafe.defaults.base_pattern = "relative";
  _require (_rejects<std::invalid_argument> ([&] { shots.start (unsafe); }));
  unsafe = target;
  unsafe.defaults.subdirectory = "../$(JOBCODE)";
  _require (_rejects<std::invalid_argument> ([&] { shots.start (unsafe); }));
  const auto next = shots.receive (store, { "/DCIM", "external.ppm" }, {});
  _require (next.path == studio / "20260102_0003.ppm");
  shots.start (target);
  const auto switched = shots.receive (store, button, {});
  _require (switched.path
            == paths.output / "field/work/20260102_field/20260102_0004.ppm");
  _require (switched.version
            && read_facts (store, *switched.version).metadata.at ("jobcode")
                   == "field");

  // an offline original still reserves its location in the catalog
  shots.restart_sequence ();
  arrival fresh;
  const auto note = [&] (arrival file) { fresh = std::move (file); };
  shots.capture (store, { "fresh" }, note, {});
  const auto path = switched.path.parent_path () / "20260102_0001.ppm";
  _require (fresh.path == path);
  std::filesystem::rename (path, paths.home / "offline.ppm");
  shots.restart_sequence ();
  shots.capture (store, { "resume" }, note, {});
  _require (fresh.path == switched.path.parent_path () / "20260102_0002.ppm"
            && !std::filesystem::exists (path));
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  _frames (paths);
  _destinations (paths);
  auto data = std::make_shared<state> ();
  const auto provider = simulated (data);
  _require (bool (gphoto ().detect) == bool (DT_TEST_CAMERA));
  _require (bool (gphoto ().connect) == bool (DT_TEST_CAMERA));
  _require (provider.detect ({}) == std::vector{ where });
  destination session_folder{ paths.output, "winter" };
  session_folder.defaults.output = DT_COLORSPACE_LIN_REC709;
  session_folder.defaults.rating.initial = 3;
  session_folder.defaults.tags = { "winter" };
  session_folder.defaults.metadata["title"] = "indoors";
  std::vector<arrival> received;
  const auto report
      = [&] (arrival file) { received.push_back (std::move (file)); };
  {
    session shots (where, provider.connect (where, {}), session_folder);
    _require (_rejects<std::invalid_argument> (
        [&] { shots.start ({ paths.output, ".." }); }));
    _require (_rejects<std::invalid_argument> (
        [&] { shots.start ({ paths.output, "winter", "{unknown}" }); }));
    _require (_rejects<std::invalid_argument> (
        [&] { shots.receive (store, { "/", "../bad" }, {}); }));
    _require (shots.files ({}).size () == 3
              && shots.thumbnail (button, {}).id () == swatch (50).id ());
    _require (_rejects<std::invalid_argument> (
        [&] { shots.set ("iso", std::string ("800"), {}); }));
    _require (_rejects<std::invalid_argument> (
        [&] { shots.set ("batterylevel", std::string ("1%"), {}); }));
    _require (_rejects<std::invalid_argument> (
        [&] { shots.set ("manualfocusdrive", 300.f, {}); }));
    shots.set ("iso", std::string ("200"), {});
    _require (data->iso == "200");
    shots.live (true, {});
    _require (data->finder && shots.preview ({}).id () == swatch (255).id ());

    const auto dir = paths.output / "winter";
    const auto original = dir / "winter_0001.ppm";
    std::filesystem::create_directories (dir);
    std::ofstream (original) << "untouched";
    data->before_shutter = [&]
      {
        catalog_store observer (paths.database);
        catalog_write writer (observer);
        auto request = find_handoff (
            observer,
            "capture/burst/" + std::to_string (data->clicks.load ()));
        _require (request && request->status == handoff_status::unknown
                  && !request->deduplicated);
      };
    shots.capture (store, { "burst", 2, 0ms, 1, 1 }, report, {});
    _require (data->clicks == 6 && received.size () == 6
              && data->shutter == "1/500");
    _require (data->captured
              == std::vector<std::string>{ "1/250", "1/500", "1/1000", "1/250",
                                           "1/500", "1/1000" });
    std::string text;
    std::ifstream (original) >> text;
    _require (text == "untouched"
              && received.front ().path == dir / "winter_0002.ppm");
    for (int i = 0; i < 6; ++i)
      {
        const auto &a = received.at (i);
        _require (a.version
                  && pinned_source::read (a.path)->id ()
                         == swatch (i + 1).id ());
        auto item = read_item (store, *a.version);
        _require (item.version.head
                  && item.facts.metadata.at ("title") == "indoors");
        _require (item.facts.rating == 3
                  && item.facts.tags.contains ("winter"));
        _require (item.facts.metadata.at ("jobcode") == "winter");
        _require (load_revision (store, *item.version.head).root->output.type
                  == DT_COLORSPACE_LIN_REC709);
      }
    data->before_shutter = {};
    _require (_rejects<std::invalid_argument> (
        [&]
          { shots.capture (store, { "burst", 2, 0ms, 1, 1 }, report, {}); }));
    _require (!shots.receive (store, button, {}).version
              && !std::filesystem::exists (dir / "winter_0008.ppm"));
    const auto pair = shots.receive (store, { "/DCIM", "photo.JPG" }, {});
    _require (pair.path == dir / "winter_0007.JPG" && pair.version);
    data->program = "P";
    _require (_rejects<std::invalid_argument> (
        [&] { shots.capture (store, { "program", 1, 0ms, 1 }, report, {}); }));
    data->program = "M";
    _require (_rejects<std::invalid_argument> (
        [&]
          { shots.capture (store, { "range", 1, 0ms, 1, 3 }, report, {}); }));
    _require (data->clicks == 6);

    std::stop_source stop;
    data->after_transfer = [&]
      {
        stop.request_stop ();
        data->lost = true;
      };
    _require (_rejects<job_canceled> (
        [&]
          {
            shots.capture (store, { "after", 3 }, report, stop.get_token ());
          }));
    _require (received.size () == 7 && received.back ().version
              && data->clicks == 7);
    _require (read_item (store, *received.back ().version).version.source
              == swatch (7).id ());
    _require (_rejects<disconnected> ([&] { shots.listen ({}); }));
    data->after_transfer = {};
  }
  _require (!data->finder && data->closed == 1);

  data->lost = false;
  session again (where, provider.connect (where, {}), session_folder);
  _require (!again.receive (store, button, {}).version);
  data->lose_download = true;
  _require (_rejects<disconnected> (
      [&] { again.capture (store, { "before" }, report, {}); }));
  _require (find_handoff (store, "capture/before/0")->status
            == handoff_status::delivered);
  data->lose_download = false;
  data->lose_receipt = true;
  _require (_rejects<disconnected> (
      [&] { again.capture (store, { "lost" }, report, {}); }));
  _require (data->clicks == 9 && unresolved_handoffs (store).size () == 1);
  catalog_store reopened (paths.database);
  _require (find_handoff (reopened, "capture/lost/0")->status
            == handoff_status::unknown);
  _require (_rejects<std::invalid_argument> (
      [&] { again.capture (reopened, { "lost" }, report, {}); }));
  _require (data->clicks == 9 && received.size () == 7);
  browse_session library;
  library.refresh (store);
  _require (library.size () == 8);

  work_queue jobs;
  std::binary_semaphore armed{ 0 };
  auto delayed = jobs.submit (
      [&] (std::stop_token stop)
        {
          catalog_store local (paths.database);
          armed.release ();
          again.capture (local, { "delayed", 1, 60s }, report, stop);
        });
  armed.acquire ();
  delayed->cancel ();
  _require (_rejects<job_canceled> ([&] { delayed->get (); }));
  _require (data->clicks == 9 && !find_handoff (store, "capture/delayed/0"));
}
