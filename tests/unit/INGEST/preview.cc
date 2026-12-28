/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "ops/exposure/settings.h"
#include "ops/watermark/settings.h"
#include "runtime/photo.h"
#include "session/jobs/film_jobs.hpp"
#include "session/jobs/library_jobs.hpp"
#include "session/thumbnail.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECORDS/state.h"

#include <bit>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

static void
_watermark (catalog_store &store, edit_events &events, const fs::path &root,
            const bound_target &monitor)
{
  const auto file = root / "red.tif";
  write_chart (file);
  constexpr std::string_view svg
      = R"svg(<svg xmlns="http://www.w3.org/2000/svg" width="5" height="3"><rect width="5" height="3" fill="$(FILE_NAME)"/></svg>)svg";
  const pinned_asset mark (
      { std::bit_cast<const std::uint8_t *> (svg.data ()), svg.size () });
  revision_resources resources;
  resources.assets.emplace (mark.id (), mark);
  save_preset (store, "from file",
               { ops::watermark_settings{ .filename = "test.svg",
                                          .artwork = mark.id () },
                 { "filename", "artwork" } },
               resources, { .automatic = true });
  const auto scan = list_imports (store, root, {}, {}, std::array{ file });
  auto candidate
      = import_thumbnail (store, scan.files.at (0), 96, monitor, {}, {});
  const auto preview = render_thumbnail (candidate);
  auto ids
      = import_photos (store, events, std::array{ prepare_import (file) });
  browse_session board;
  board.refresh (store);
  const auto slot = board.position (ids.front ()).value ();
  const auto ticket = capture_thumbnail (store, board.page (slot, 1), 0,
                                         thumbnail_kind::edited, 96, monitor);
  const auto imported = render_thumbnail (ticket);
  check (imported.frame.pixels (2, 1, 0) > .99f);
  for (int c = 0; c < 3; ++c)
    check (preview.frame.pixels (2, 1, c) == imported.frame.pixels (2, 1, c));
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto root = paths.output, folder = root / "roll",
             raw = folder / "item.DNG";
  fs::create_directory (folder);
  write_bayer (raw, true);
  const auto name = root / "image.tif";
  write_chart (name);
  const auto few = list_imports (store, root, {}, {});
  check (few.files.size () == 1 && !few.files.front ().known);
  const import_options only_raw{ .recursive = true, .raw_only = true };
  auto scan = list_imports (store, root, only_raw, {});
  check (scan.files.size () == 1 && scan.files[0].path == raw);
  save_preset (
      store, "camera", { ops::exposure_settings{ 2 }, { "ev" } }, {},
      { .automatic = true, .conditions = { { "model", "test camera" } } });
  const auto monitor = bind_target (
      { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  const auto before
      = import_thumbnail (store, scan.files[0], 96, monitor, {}, {});
  const auto first = render_thumbnail (before);
  const auto ids
      = import_photos (store, events, std::array{ prepare_import (raw) });
  auto board = browse_session{};
  board.refresh (store);
  auto edited = capture_thumbnail (store, board.page (0, 1), 0,
                                   thumbnail_kind::edited, 96, monitor);
  const auto darkroom
      = load_revision (store, *find_version (store, ids[0])->head);
  check (**before->root == *darkroom.root);
  const auto second = render_thumbnail (edited);
  const auto bounds = first.frame.pixels.bounds ();
  const auto decoded = decode_original (*darkroom.root, darkroom.resources);
  render_options view{ photo_bounds (*darkroom.root, decoded) };
  view.display = display_targets{ monitor, {} };
  const auto request
      = capture_request (darkroom.root, darkroom.resources, view);
  const auto shown = make_frame (*request, evaluate_photo (request, decoded));
  check (bounds == second.frame.pixels.bounds ()
         && bounds == shown.pixels.bounds ());
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 3; ++c)
        check (
            first.frame.pixels (x, y, c) == second.frame.pixels (x, y, c)
            && std::abs (first.frame.pixels (x, y, c) - shown.pixels (x, y, c))
                   <= 1e-6f);
  fs::copy_file (raw, root / "other.dng");
  check (
      list_imports (store, root, { .raw_only = true }, {}).files.at (0).known);
  import_options pending{ .selected = { { raw, scan.files[0].source } } };
  auto selected = freeze_files (store, ids);
  write_chart (raw, 3);
  auto refresh = operate_files (store, events, library_action::refresh,
                                selected, {}, {});
  check (refresh.replaced == std::vector{ raw } && refresh.refreshed.empty ());
  check (rejected (
      [&] { import_thumbnail (store, scan.files[0], 96, monitor, {}, {}); }));
  const auto stale = prepare_imports ({ raw }, pending, {}, {}, &store);
  check (stale.photos.empty () && stale.failures.size () == 1);
  import_options options{ .jobcode = "test",
                          .subdirectory = "$(YEAR)$(MONTH)$(DAY)_$(JOBCODE)",
                          .filename = "$(SEQUENCE).$(FILE_EXTENSION)",
                          .base_pattern = "$(HOME)/copies" };
  options.environment.time = import_datetime ("2024:02:29");
  check (options.environment.time == "2024-02-29T00:00:00");
  check (import_datetime ("2024:02:29 16:05:27.123")
         == "2024-02-29T16:05:27.123");
  check (rejected ([] { import_datetime ("2023:02:29"); }));
  check (rejected ([] { import_datetime ("wrong"); }));
  const auto dir = paths.home / "copies/20240229_test";
  fs::create_directories (dir);
  write_chart (dir / "0001.tif", 7);
  auto copied = prepare_imports ({ name }, options, {}, {}, &store);
  check (copied.photos.at (0).location == dir / "0002.tif");
  options.original_name = true;
  options.filename = "same_$(CONFLICT).tif";
  write_chart (dir / name.filename (), 5);
  copied = prepare_imports ({ name }, options, {}, {}, &store);
  check (copied.photos.at (0).location == dir / "same_01.tif");
  _watermark (store, events, root, monitor);
}
