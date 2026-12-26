/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/edited_export.h"
#include "session/session_store.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <fstream>

using namespace dt;
namespace fs = std::filesystem;

static int
_run (const fs::path &catalog, std::string id, const fs::path &output)
{
  std::string cli = DT_CLI_PATH, database = catalog.string (),
              path = output.string ();
  char *args[]
      = { cli.data (), database.data (), id.data (), path.data (), nullptr };
  pid_t pid;
  if (posix_spawn (&pid, args[0], nullptr, nullptr, args, environ))
    throw std::runtime_error ("cannot launch darktable-cli");
  int status;
  if (waitpid (pid, &status, 0) != pid || !WIFEXITED (status))
    throw std::runtime_error ("darktable-cli did not exit normally");
  return WEXITSTATUS (status);
}

int
main ()
{
  cases::profile paths;
  unsetenv ("DISPLAY");
  unsetenv ("WAYLAND_DISPLAY");
  unsetenv ("DBUS_SESSION_BUS_ADDRESS");
  const auto original = paths.home / "a chart.tif";
  const auto direct = paths.output / "direct.tif";
  const auto output = paths.output / "from cli.tif";
  const auto absent = paths.output / "absent.tif";
  cases::write_chart (original);
  version_id id, blank;
  {
    catalog_store store (paths.database);
    edit_events events;
    id = import_source (store, events, original);
    auto doc = document_session::open (store, id);
    edit image = *doc.editor.current ();
    image.working = DT_COLORSPACE_LIN_REC709;
    image.output.type = DT_COLORSPACE_LIN_REC709;
    constexpr mask_id shared{ 3 };
    image.stack
        = { { instance_id{ 2 }, exposure_settings{ 1 }, true, shared },
            { instance_id{ 9 }, exposure_settings{ -1 }, true, shared },
            { instance_id{ 1 }, exposure_settings{ 0, .02f } } };
    image.masks
        = { { shared,
              { instance_id{ 2 },
                threshold{ guide::candidate, channel::red, .5f }, .5f } } };
    doc.editor.apply (cases::valid (image));
    if (!doc.save (store, events))
      return 1;
    blank = duplicate_version (store, events, id, false);
    const auto job = pin_export (doc.editor.current (), doc.resources,
                                 { { 0, 0, 5, 3 } }, { direct });
    if (deliver_file (job).status != file_status::delivered)
      return 2;

    const auto valid
        = decode_source (job.request->original (), decode_quality::full,
                         DT_COLORSPACE_LIN_REC709);
    const auto reject = [&] (const decoded_image &input)
      {
        auto wrong = job;
        wrong.output.path = absent;
        return deliver_decoded (wrong, input).status == file_status::failed
               && !fs::exists (absent);
      };
    auto input = valid;
    input.source = {};
    if (!reject (input))
      return 3;
    input = valid;
    input.facts.quality = decode_quality::camera_preview;
    if (!reject (input))
      return 4;
    input = valid;
    input.facts.working = DT_COLORSPACE_LIN_REC2020;
    if (!reject (input))
      return 5;
  }

  const auto before = pinned_source::read (paths.database).value ().id ();
  const auto version = std::to_string (id.value);
  if (_run (paths.database, version, output))
    return 6;
  const auto published = pinned_source::read (output).value ();
  if (published.id () != pinned_source::read (direct).value ().id ())
    return 7;
  const auto decoded = decode_source (published, decode_quality::full,
                                      DT_COLORSPACE_LIN_REC709);
  if (decoded.facts.embedded_profile->id ()
      != linear_icc (DT_COLORSPACE_LIN_REC709).id ())
    return 8;
  // the red patch at 1.125 of its light, then a black level of .02
  constexpr cases::rgba red{ 1.105f / .98f, -.02f / .98f, -.02f / .98f, .25f };
  for (int c = 0; c < 4; ++c)
    if (!(std::abs (decoded.rgb () (0, 1, c) - red[c]) < .000005f))
      return 9;
  if (_run (paths.database, version, output) != 1)
    return 10;
  if (_run (paths.database, version + "x", absent) != 1
      || _run (paths.database, std::to_string (blank.value), absent) != 1
      || _run (paths.database, "999", absent) != 1)
    return 11;
  const auto missing = paths.home / "missing.db";
  if (_run (missing, version, absent) != 1 || fs::exists (missing))
    return 12;

  fs::remove (original);
  if (_run (paths.database, version, output) != 1
      || _run (paths.database, version, absent) != 1)
    return 13;
  std::ofstream (original) << "replaced";
  if (_run (paths.database, version, absent) != 1 || fs::exists (absent))
    return 14;
  if (pinned_source::read (output).value ().id () != published.id ()
      || pinned_source::read (paths.database).value ().id () != before)
    return 15;
}
