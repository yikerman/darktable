/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/exposure.h"
#include "ops/exposure/settings.h"
#include "runtime/dispatch.h"
#include "session/jobs/derived_images.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#ifdef DT_TEST_DESK
#include "tests/unit/DESK/steps.h"
#endif

#include <fstream>
#include <semaphore>
#include <source_location>

namespace
{
using namespace dt;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

void
_require (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "lifecycle check failed at %s:%u\n",
                    at.file_name (), at.line ());
      std::abort ();
    }
}

struct gate
{
  std::binary_semaphore entered{ 0 }, release{ 0 };
  void
  hold ()
  {
    entered.release ();
    _require (release.try_acquire_for (15s));
  }
  void
  wait ()
  {
    _require (entered.try_acquire_for (15s));
  }
};

struct workload
{
  const cases::profile &paths;
  const backend device;
  const bool inference = ai::inference_available ();
  gate render{}, restore{};
  std::atomic<int> canceled{};
  const std::shared_ptr<render_dispatch> engine
      = std::make_shared<render_dispatch> (execution_options{
          .device = device, .work_bytes = 32 << 20, .cache_bytes = 0 });

  int
  expose (std::stop_token stop)
  try
    {
      constexpr pixel_rect area{ 0, 0, 96, 64 };
      const pinned_source file{ std::array<std::uint8_t, 1>{ 7 } };
      revision_resources resources;
      resources.originals.emplace (file.id (), file);
      edit root;
      root.source = file.id ();
      root.stack = { { { 1 }, exposure_settings{ 1 } } };
      auto pixels = image_buffer::allocate (
          area, { color_model::rgb, channel_role::alpha });
      for (int y = 0; y < area.height; ++y)
        for (int x = 0; x < area.width; ++x)
          for (int c = 0; c < 4; ++c)
            pixels (x, y, c) = c == 3 ? .75f : .125f;
      const decoded_image frame{ file.id (),
                                 { .decoder = image_decoder::tiff,
                                   .full = area,
                                   .active = area,
                                   .working = root.working },
                                 pixels };
      auto request
          = capture_request (cases::valid (root), resources,
                             { .region = area, .through = instance_id{ 1 } });
      tile_stats stats;
      auto result = engine->analyze (
          request, frame,
          [&] (device_chain &chain, const image_buffer &input,
               const bound_operation &, const operation_context &,
               const memory_budget &, std::stop_token)
            {
              _require (chain.target () == device);
              auto out = chain.allocate (input.bounds (), input.format (),
                                         input.grid ());
              chain.submit (kernels::exposure, input, 0.f, 2.f, out);
              // retain both device buffers until the owner starts closing
              render.hold ();
              chain.complete (out);
              return typed_settings (out (0, 0, 0) == .25f
                                     && out (0, 0, 3) == .75f);
            },
          stop, &stats);
      _require (result.as<bool> () && stats.submitted && !stats.retry_code);
      if (device != backend::cpu)
        _require (stats.uploaded && stats.downloaded);
      return 1;
    }
  catch (const job_canceled &)
    {
      ++canceled;
      throw;
    }

  int
  denoise (std::stop_token stop)
  try
    {
      auto store = catalog_store::existing (paths.database);
      const auto originals
          = capture_originals (store, std::array{ version_id{ 1 } });
      restore_settings settings{ .ai = { .enabled = true,
                                         .folder = paths.home / "models",
                                         .provider = "CPU" } };
      const auto result = derive_images (store, originals, settings, stop,
                                         [&] (std::size_t n, std::size_t total)
                                           {
                                             _require (n == 1 && total == 1
                                                       && engine->used ());
                                             restore.hold ();
                                           });
      _require (result.imported.size () == 1);
      return 1;
    }
  catch (const job_canceled &)
    {
      ++canceled;
      throw;
    }

  void
  release ()
  {
    _require (engine->used ());
    render.release.release ();
    if (inference)
      restore.release.release ();
  }

  void
  verify (bool stop)
  {
    _require (!engine->used () && canceled == (stop ? 1 + inference : 0));
    if (inference)
      {
        auto db = catalog_store::read_only (paths.database);
        const auto file = paths.output / "chart_denoise.tif";
        _require (fs::exists (file) == !stop);
        _require (location_versions (db, file).size () == (stop ? 0u : 1u));
      }
  }
};

#ifdef DT_TEST_DESK
void
_run (GtkApplication *app, workload &w, bool stop)
{
  cases::desktop host (app, w.paths.database);
  host.set_engine (w.engine);
  cases::wait ([&] { return !host.busy (); });
  int replies = 0;
  const auto reply = [&] (std::optional<int> value, bool canceled)
    {
      _require (value == 1 && !canceled);
      ++replies;
      return job_report{};
    };
  host.jobs ().start (
      "render", [&] (std::stop_token token, job_progress &)
        { return w.expose (token); }, reply);
  w.render.wait ();
  if (w.inference)
    {
      host.jobs ().start (
          "restore", [&] (std::stop_token token, job_progress &)
            { return w.denoise (token); }, reply);
      w.restore.wait ();
    }
  host.set_engine (std::make_shared<render_dispatch> ());
  bool heartbeat = false, settled = false;
  auto wake = gtk::idle (
      [&]
        {
          heartbeat = true;
          w.release ();
        });
  if (!stop)
    cases::wait ([&] { return replies == 1 + w.inference; });
  host.leave (
      [&]
        {
          _require (heartbeat && !host.busy ());
          settled = true;
        });
  cases::wait ([&] { return settled; });
  _require (replies == (stop ? 0 : 1 + w.inference));
}
#else
void
_run (workload &w, bool stop)
{
  work_queue workers{ 2 };
  auto render = workers.submit ([&] (std::stop_token token)
                                  { return w.expose (token); });
  w.render.wait ();
  std::optional<job<int>> restore;
  if (w.inference)
    {
      restore = workers.submit ([&] (std::stop_token token)
                                  { return w.denoise (token); });
      w.restore.wait ();
    }
  workers.close ();
  if (stop)
    {
      render->cancel ();
      if (restore)
        restore->cancel ();
    }
  w.release ();
  workers.drain ();
  const auto status = stop ? job_status::canceled : job_status::completed;
  _require (render->status () == status
            && (!restore || restore->status () == status));
}
#endif
}

int
main (int argc, char **argv)
{
  const cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "opencl"
                          ? backend::opencl
                          : backend::vulkan;
  if (ai::inference_available ())
    {
      const auto pack = paths.home / "denoise";
      fs::create_directory (pack);
      std::ofstream (pack / "config.json")
          << R"({"id":"denoise","task":"denoise","attributes":{"input_sizes":[128]}})";
      fs::copy_file (DT_GRAPH, pack / "model.onnx");
      ai::install (paths.home / "models", pack);
      const auto file = paths.output / "chart.tif";
      cases::write_chart (file);
      catalog_store store (paths.database);
      edit_events events;
      const auto photo = prepare_import (file);
      _require (import_photos (store, events, { &photo, 1 }).front ()
                == version_id{ 1 });
    }
#ifdef DT_TEST_DESK
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.devices", G_APPLICATION_NON_UNIQUE);
  _require (g_application_register (G_APPLICATION (app), nullptr, nullptr));
#endif
  for (bool cancel : { true, false })
    {
      workload w{ paths, device };
#ifdef DT_TEST_DESK
      _run (app, w, cancel);
#else
      _run (w, cancel);
#endif
      w.verify (cancel);
    }
}
