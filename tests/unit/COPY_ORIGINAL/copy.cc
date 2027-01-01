/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/export_batch.h"
#include "tests/unit/COPY_ORIGINAL/fixture.h"
#include "tests/unit/RECORDS/state.h"

#include <fstream>
#include <future>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto a = paths.home / "base.tif", b = paths.home / "layer.tif";
  const auto ids = std::array{ cases::layered_photo (store, events, a, b) };
  const auto original = pinned_source::read (a).value ();
  const auto layer = pinned_source::read (b).value ();
  change_facts (store, events, ids,
                { .metadata = { { "title", "morning" } } });
  auto copy = default_export (export_format::copy);
  copy.output.path = paths.output;
  copy.pattern = "$(FILE_NAME)-$(TITLE)-$(WIDTH.EXPORT)x$(HEIGHT.EXPORT)";
  auto render = default_export (export_format::tiff);
  render.output.path = paths.output;
  render.pattern = "render";

  for (const auto &settings :
       { std::array{ copy, render }, std::array{ render, copy } })
    {
      const auto jobs = capture_exports (store, ids, settings);
      fs::rename (b, paths.home / "away");
      const auto results = run_exports (jobs);
      check (results.size () == 2);
      for (const auto &out : results)
        check (out.file.value ().status == file_status::delivered);
      fs::rename (paths.home / "away", b);
    }

  fs::rename (b, paths.home / "away");
  const auto mixed
      = run_exports (capture_exports (store, ids, std::array{ render, copy }));
  check (mixed.at (0).file.value ().status == file_status::failed
         && !fs::exists (mixed[0].path));
  check (mixed.at (1).file.value ().status == file_status::delivered
         && pinned_source::read (mixed[1].path) == original);

  copy.conflict = export_conflict::replace;
  auto jobs = capture_exports (store, ids, std::array{ copy });
  auto &batch = jobs.front ();
  auto &item = batch.items.front ();
  check (item.output.path == paths.output / "base-morning-5x3.tif");
  fs::rename (paths.home / "away", b);
  for (const auto &path : { a, b })
    {
      item.output.path = path;
      check (run_batch (batch).front ().file.value ().status
             == file_status::failed);
    }
  check (pinned_source::read (a) == original
         && pinned_source::read (b) == layer);

  item.output.path = paths.output / "invalid.tif";
  const auto pinned = pin_export (item.root, item.resources, {}, item.output);
  check (!pinned.request);
  const auto refuses = [&] (auto change)
    {
      auto bad = pinned;
      change (bad.output);
      check (cases::rejected ([&] { validate_export (bad); })
             && deliver_file (bad).status == file_status::failed
             && !fs::exists (bad.output.path));
    };
  refuses ([] (auto &out) { out.format = export_format::tiff; });
  refuses ([] (auto &out) { out.quality = 90; });
  refuses ([] (auto &out) { out.tiff_predictor = true; });
  refuses ([] (auto &out) { out.selected_metadata.emplace (); });
  refuses ([] (auto &out) { out.mask_name = "sky"; });
  item.output.path = a / "unwritable.tif";
  check (run_batch (batch).front ().file.value ().status
         == file_status::failed);

  item.output.path = paths.output / "queued.tif";
  std::stop_source canceled;
  canceled.request_stop ();
  check (!run_exports (jobs, canceled.get_token ()).front ().file
         && !fs::exists (item.output.path));
  work_queue queue;
  std::promise<void> release;
  auto pending = queue.submit (
      [jobs, ready = release.get_future ()] (std::stop_token stop)
        {
          ready.wait ();
          return run_exports (jobs, stop).front ();
        });
  std::ofstream (a) << "changed";
  release.set_value ();
  const auto delivered = pending->get ();
  check (delivered.file.value ().status == file_status::delivered
         && delivered.file->content == original.id ()
         && pinned_source::read (delivered.path) == original);
  const auto missing
      = run_exports (capture_exports (store, ids, std::array{ copy }))
            .front ();
  check (missing.file.value ().status == file_status::failed);
}
