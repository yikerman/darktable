/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/camera.hpp"
#include "tests/unit/CAMERA/device.h"
#include "tests/unit/support/profile.h"

#include <cstdio>
#include <source_location>
#include <thread>

using namespace dt;
using namespace dt::camera;
using namespace dt::camera::test;
using namespace std::chrono_literals;

static void
_check (bool ok, std::source_location site = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "camera handoff at line %u\n", site.line ());
      std::abort ();
    }
}

int
main ()
{
  cases::profile paths;
  auto source = std::make_shared<state> ();
  const auto monitor
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  catalog_store db (paths.database);
  work_queue workers (3);
  controller device (paths.database, workers, monitor, simulated (source));
  destination target{ paths.output };
  auto connect = [&]
    {
      device.connect (where, target);
      const auto limit = std::chrono::steady_clock::now () + 5s;
      while (!device.connected () && std::chrono::steady_clock::now () < limit)
        {
          auto result = device.poll ();
          _check (!result.lost && result.error.empty ());
          std::this_thread::sleep_for (1ms);
        }
      _check (device.connected ());
    };
  connect ();
  source->block_file = true;
  device.capture ({ "original" });
  const auto limit = std::chrono::steady_clock::now () + 5s;
  while (!source->clicks && std::chrono::steady_clock::now () < limit)
    {
      device.poll ();
      std::this_thread::sleep_for (1ms);
    }
  _check (source->entered.try_acquire_for (2s));
  device.disconnect ();
  connect ();
  _check (source->clicks == 1);
  source->proceed.release ();
  const auto done = std::chrono::steady_clock::now () + 5s;
  while (!source->closed && std::chrono::steady_clock::now () < done)
    std::this_thread::sleep_for (1ms);
  _check (source->closed == 1);
  const auto imported = source_versions (db, swatch (1).id ());
  _check (imported.size () == 1);
  const auto notice = device.poll ();
  _check (notice.arrivals.empty ());
  _check (notice.imported == imported);
  _check (device.poll ().imported.empty () && source->clicks == 1);
}
