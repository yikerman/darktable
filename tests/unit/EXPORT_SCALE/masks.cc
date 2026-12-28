/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/render_assets.h"
#include "ops/borders/settings.h"
#include "ops/exposure/settings.h"
#include "runtime/dispatch.h"
#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using cases::check, cases::close;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto original = paths.home / "source.tif";
  cases::write_chart (original);
  const auto ids
      = import_photos (store, events, std::array{ prepare_import (original) });
  const auto source = pinned_source::read (original).value ();
  edit image;
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC709;
  const mask_id sky{ 8 }, ground{ 2 };
  image.stack = { { { 9 }, exposure_settings{}, true, sky, .5f },
                  { { 3 }, exposure_settings{}, true, ground },
                  { { 2 }, exposure_settings{}, true, sky },
                  { { 6 },
                    exposure_settings{},
                    true,
                    {},
                    .125f,
                    DEVELOP_BLEND_NORMAL2,
                    "uniform" },
                  { { 7 }, exposure_settings{}, false, sky },
                  { { 8 }, exposure_settings{} },
                  { { 5 }, ops::borders_settings{ .size = 1.f / 3 } } };
  auto plane = image_buffer::allocate (
      { 0, 0, 5, 3 }, { color_model::none, channel_role::coverage });
  for (int y = 0; y < 3; ++y)
    for (int x = 0; x < 5; ++x)
      plane (x, y) = .5f;
  const auto asset = encode_raster (plane);
  image.masks = {
    { sky, mask{ .producer = { 9 }, .value = asset.id (), .name = "sky" } },
    { ground, mask{ .producer = { 3 }, .value = .75f, .name = "ground" } },
    { mask_id{ 3 }, mask{ .producer = { 3 }, .value = 0.f, .name = "unused" } }
  };
  live_export live{ ids.front (), cases::valid (image), {} };
  live.resources.originals.emplace (source.id (), source);
  live.resources.assets.emplace (asset.id (), asset);
  auto settings = default_export (export_format::tiff);
  settings.output.path = paths.output;
  settings.pattern = "layers";
  settings.size = { size_unit::scale, 0, 0, 300, ".8" };
  settings.delivery.depth = precision::f32;
  check (!decode_export (R"({"format":"tiff"})").delivery.all_masks);
  settings.delivery.all_masks = true;
  check (decode_export (encode_export (settings)).delivery.all_masks);
  for (const auto *bad :
       { R"({"format":"jpeg","all_masks":true})",
         R"({"format":"copy","all_masks":true})",
         R"({"format":"tiff","all_masks":true,"mask":"sky"})",
         R"({"format":"tiff","all_masks":true,"mask_name":"sky"})",
         R"({"format":"tiff","all_masks":true,"mask_id":8})" })
    check (cases::refuses ([&] { decode_export (bad); }));
  const auto captured
      = capture_exports (store, ids, std::array{ settings }, &live);
  auto incomplete = captured.front ();
  incomplete.delivery.all_masks = false;
  incomplete.delivery.plane = sky;
  const auto missing = paths.output / "incomplete.tif";
  incomplete.items.front ().output.path = missing;
  check (run_batch (incomplete).front ().file->status == file_status::failed);
  check (!std::filesystem::exists (missing));
  for (const auto *bad : { R"({"format":"tiff","mask_id":8})",
                           R"({"format":"tiff","mask_name":"sky"})" })
    check (cases::refuses ([&] { decode_export (bad); }));
  settings.delivery.mask = "sky";
  check (cases::refuses (
      [&] { capture_exports (store, ids, std::array{ settings }, &live); }));
  settings.delivery.all_masks = false;
  settings.delivery.mask.clear ();
  const auto decoded = decode_original (image, live.resources);
  const auto &delivery = captured.front ().delivery;
  auto options = delivery_options (delivery, image, decoded, color_model::rgb);
  const auto request = capture_request (live.root, live.resources, options);
  options.all_masks = false;
  const auto plain = capture_request (live.root, live.resources, options);
  const memory_budget budget (1 << 20);
  {
    const auto result = evaluate_tiled (request, decoded, budget, { 1, 1 });
    check (result.masks.size () == 4);
    check (budget.used () == 6 * 4 * (4 + 4) * sizeof (float));
    const auto whole = evaluate_photo (request, decoded);
    for (const auto &[id, mask] : result.masks)
      {
        check (mask.bounds () == pixel_rect{ 0, 0, 6, 4 });
        check (mask.grid () == options.grid);
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 6; ++x)
            close (mask (x, y), whole.masks.at (id) (x, y), 1e-6);
      }
  }
  check (!budget.used ());
  render_dispatch dispatch ({ .edge = 2 });
  render_stats stats;
  check (dispatch.render (plain, decoded).masks.empty ());
  check (dispatch.render (request, decoded, {}, &stats).masks.size () == 4
         && !stats.reused);
  check (dispatch.render (request, decoded, {}, &stats).masks.size () == 4
         && stats.reused);
  const auto results = run_exports (captured);
  check (results.front ().file->status == file_status::delivered);
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFOpen (results.front ().path.c_str (), "r"), TIFFClose);
  check (file && TIFFNumberOfDirectories (file.get ()) == 5);
  const std::array names{ "sky", "ground", "sky 2", "uniform" };
  const std::array values{ .25f, .75f, .5f, .125f };
  for (int i = 0; i < 4; ++i)
    {
      char *name;
      std::array<float, 24> row;
      check (TIFFReadDirectory (file.get ())
             && TIFFGetField (file.get (), TIFFTAG_PAGENAME, &name)
             && std::string_view (name) == names[i]);
      check (TIFFReadScanline (file.get (), row.data (), 2) >= 0);
      close (row[8], values[i], 1e-6);
      check (row[0] == 0 && row[3] == 1);
    }
  auto batch = captured.front ();
  auto &item = batch.items.front ();
  if (format_available (export_format::xcf))
    {
      item.output.path = paths.output / "budget.xcf";
      item.output.format = export_format::xcf;
      // each tile fits, but the XCF memory file alone exceeds this budget
      batch.execution = std::make_shared<render_dispatch> (execution_options{
          .edge = 1, .work_bytes = 4096, .cache_bytes = 0 });
      check (batch.execution->render (request, decoded).masks.size () == 4);
      const auto rejected = run_batch (batch);
      check (rejected.front ().file->status == file_status::failed
             && !std::filesystem::exists (item.output.path));
      check (batch.execution->used () == 0);
      batch.execution.reset ();
      item.output.format = export_format::tiff;
    }
  item.output.path = paths.output / "empty.tif";
  image.stack.clear ();
  image.masks.clear ();
  item.root = cases::valid (image);
  check (run_batch (batch).front ().file->status == file_status::delivered);
  file.reset (TIFFOpen (item.output.path.c_str (), "r"));
  check (file && TIFFNumberOfDirectories (file.get ()) == 1);
  for (auto format : { export_format::copy, export_format::png })
    {
      item.output.path = paths.output / "rejected";
      item.output.format = format;
      check (run_batch (batch).front ().file->status == file_status::failed
             && !std::filesystem::exists (item.output.path));
    }
}
