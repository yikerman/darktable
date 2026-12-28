/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/input.h"
#include "core/work_queue.h"
#include "ops/denoiseprofile/settings.h"
#include "ops/rawdenoise/settings.h"
#include "session/jobs/derived_images.hpp"
#include "session/jobs/library_jobs.hpp"
#include "session/prepare_import.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <csignal>
#include <fstream>
#include <source_location>
#include <sys/resource.h>

namespace
{
using namespace dt;
namespace fs = std::filesystem;
void
_require (bool ok,
          std::source_location where = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("original job failed at "
                              + std::to_string (where.line ()));
}
std::size_t
_count (const fs::path &folder)
{
  return std::size_t (std::ranges::distance (fs::directory_iterator (folder)));
}
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  auto dir = paths.output;
  auto a = dir / "a.dng", b = dir / "b.dng";
  cases::write_sensor (a, { .kind = input_kind::bayer });
  cases::write_sensor (b, { .kind = input_kind::bayer },
                       [] (int, int) { return .5f; });
  auto originals = std::array{ prepare_import (a), prepare_import (b) };
  auto ids = import_photos (store, events, originals);
  auto inputs = capture_originals (store, ids);
  hdr_settings hdr{ .auto_align = false };
  std::stop_source stop;
  try
    {
      derive_images (store, inputs, hdr, stop.get_token (),
                     [&] (auto, auto) { stop.request_stop (); });
      return 1;
    }
  catch (const job_canceled &)
    {
    }
  _require (_count (dir) == 2
            && location_versions (store, dir / "a-hdr.dng").empty ());
  struct rlimit saved;
  _require (!getrlimit (RLIMIT_FSIZE, &saved));
  std::signal (SIGXFSZ, SIG_IGN);
  struct rlimit full{ 1, saved.rlim_max };
  _require (!setrlimit (RLIMIT_FSIZE, &full));
  bool failed = false;
  try
    {
      derive_images (store, inputs, hdr);
    }
  catch (const std::exception &)
    {
      failed = true;
    }
  _require (!setrlimit (RLIMIT_FSIZE, &saved));
  _require (failed && _count (dir) == 2
            && location_versions (store, dir / "a-hdr.dng").empty ());
  std::ofstream (dir / "a-hdr.dng") << "reserved";
  auto merged = derive_images (store, inputs, hdr);
  _require (merged.files.front () == dir / "a-hdr_01.dng"
            && fs::file_size (dir / "a-hdr.dng") == 8);
  auto doc = read_document (store, merged.imported.at (0));
  auto parents = derived_from (store, doc.version.source);
  _require (parents.size () == 2
            && parents[0].source == originals[0].defaults->source
            && parents[1].source == originals[1].defaults->source);
  _require (parents[0].settings.contains ("align=false"));
  if (!ai::inference_available ())
    return 0;
  restore_settings s{ .ai = { .enabled = true,
                              .folder = paths.home / "models",
                              .provider = "CPU" } };
  auto graph = [&] (std::string task, std::string file, std::string name)
    {
      auto pack = paths.home / task;
      fs::create_directory (pack);
      std::ofstream (pack / "config.json")
          << "{\"id\":\"" << task << "\",\"task\":\"" << task
          << R"(","attributes":{"input_sizes":[128]}})";
      fs::copy_file (fs::path (DT_NETWORKS) / file, pack / name);
      return ai::install (s.ai.folder, pack);
    };
  auto denoise = graph ("denoise", "blur.onnx", "model.onnx");
  graph ("upscale", "model_x2.onnx", "model_x2.onnx");
  graph ("rawdenoise", "model_bayer.onnx", "model_bayer.onnx");
  cases::write_chart (dir / "chart.tif");
  auto chart = prepare_import (dir / "chart.tif");
  auto chart_id = import_photos (store, events, { &chart, 1 });
  auto rgb = capture_originals (store, chart_id);
  auto result = derive_images (store, rgb, s);
  _require (result.files.front () == dir / "chart_denoise.tif");
  auto named = s;
  named.add_to_catalog = false;
  named.pattern = "$(FILE_FOLDER)/"
                  "$(FILE.NAME)_$(Xmp.dc.title)_$(VERSION)_$(SEQUENCE[2,7])";
  change_facts (store, events, chart_id,
                { .metadata = { { "title", "summer" } } });
  const auto copies = std::array{ rgb.front (), rgb.front () };
  std::ofstream (dir / "chart_summer_0_07.tif") << "reserved";
  auto batch = derive_images (store, copies, named);
  _require (batch.files
                == std::vector<fs::path>{ dir / "chart_summer_0_07_01.tif",
                                          dir / "chart_summer_0_08.tif" }
            && fs::file_size (dir / "chart_summer_0_07.tif") == 8);
  named.hidden.insert ("title");
  named.compression = 6;
  named.delivery = bind_target (
      { DT_COLORSPACE_FILE, "personal.icc", DT_INTENT_PERCEPTUAL, 0, 0 },
      builtin_icc (DT_COLORSPACE_ADOBERGB));
  for (const auto &[depth, predictor] :
       { std::pair{ precision::u8, PREDICTOR_HORIZONTAL },
         std::pair{ precision::u16, PREDICTOR_HORIZONTAL },
         std::pair{ precision::f32, PREDICTOR_FLOATINGPOINT },
         std::pair{ precision::u16, PREDICTOR_NONE } })
    {
      named.depth = depth;
      named.predictor = predictor != PREDICTOR_NONE;
      auto file = derive_images (store, rgb, named).files.front ();
      _require (file.filename ().string ().starts_with ("chart__0_07"));
      std::unique_ptr<TIFF, decltype (&TIFFClose)> tiff (
          TIFFOpen (file.c_str (), "r"), TIFFClose);
      std::uint16_t compression, tag, bits;
      std::uint32_t size;
      const std::uint8_t *bytes;
      _require (
          tiff && TIFFGetField (tiff.get (), TIFFTAG_COMPRESSION, &compression)
          && compression == COMPRESSION_ADOBE_DEFLATE
          && TIFFGetFieldDefaulted (tiff.get (), TIFFTAG_PREDICTOR, &tag)
          && tag == predictor
          && TIFFGetField (tiff.get (), TIFFTAG_BITSPERSAMPLE, &bits)
          && bits == sample_bits (depth)
          && TIFFGetField (tiff.get (), TIFFTAG_ICCPROFILE, &size, &bytes)
          && std::ranges::equal (std::span (bytes, size),
                                 named.delivery->profile->bytes ()));
      std::vector<std::uint8_t> row (TIFFScanlineSize (tiff.get ()));
      _require (TIFFReadScanline (tiff.get (), row.data (), 0) == 1);
    }
  ai::remove (denoise);
  auto restored = read_document (store, result.imported.at (0));
  _require (derived_from (store, restored.version.source)
                .front ()
                .settings.contains ("model.onnx="));
  s.parameters.scale = 2;
  auto large = derive_images (store, rgb, s);
  auto info = read_item (store, large.imported.front ());
  _require (info.source_metadata.at ("width") == "10"
            && info.source_metadata.at ("height") == "6");
  s.parameters.scale = 1;
  s.raw = true;
  s.parameters.tile = 96;
  auto preview = preview_restoration (store, inputs[0], s);
  _require (preview.before.bounds () == preview.after.bounds ());
  s.parameters.strength = 0;
  const recipe_options camera{ .automatic = true,
                               .matching_only = true,
                               .conditions = { { "make", "test" },
                                               { "model", "*camera" },
                                               { "kind", "raw" } } };
  save_preset (
      store, "camera",
      { ops::denoiseprofile_settings{ .strength = .7f }, { "strength" } }, {},
      camera);
  save_preset (
      store, "camera",
      { ops::rawdenoise_settings{ .threshold = .04f }, { "threshold" } }, {},
      camera);
  const auto count_denoisers = [&] (version_id id)
    {
      auto saved = read_document (store, id);
      return std::ranges::count_if (
          saved.root->stack, [] (const instance &i)
            { return operation (i.params.name).sensor_denoise; });
    };
  auto raw = derive_images (store, inputs, s);
  _require (raw.files.size () == 2 && raw.imported.size () == 2
            && raw.files.front () == dir / "a_raw-denoise.dng");
  auto decoded
      = decode_source (pinned_source::read (raw.files.front ()).value ());
  auto sensor = decode_source (pinned_source::read (a).value ());
  _require (decoded.integer_mosaic ()
            && decoded.facts.white == sensor.facts.white
            && decoded.facts.black == sensor.facts.black
            && decoded.facts.cfa == sensor.facts.cfa
            && decoded.facts.active == sensor.facts.active
            && decoded.facts.full == sensor.facts.full);
  for (int y = 0; y < sensor.facts.full.height; ++y)
    for (int x = 0; x < sensor.facts.full.width; ++x)
      _require (decoded.raw () (x, y) == sensor.raw () (x, y));

  _require (decoded.metadata.at ("neural_restore") == "raw-denoise");
  _require (count_denoisers (raw.imported.front ()) == 0);
  const auto marked = prepare_import (raw.files.front ());
  _require (matching_presets (store, "denoiseprofile", marked.metadata)
            == std::vector<std::string>{ "camera" });
  const auto manual = checked (insert_default (
      *marked.defaults, { { 500 }, ops::denoiseprofile_settings{} }));
  auto preset = load_preset (store, "denoiseprofile", "camera");
  auto applied = checked (apply_preset (*manual, { 500 }, preset));
  _require (find_instance (*applied, { 500 })
                ->params.as<ops::denoiseprofile_settings> ()
                .strength
            == .7f);
  s.mark_output = false;
  auto plain = derive_images (store, inputs, s);
  _require (!prepare_import (plain.files.front ())
                 .metadata.contains ("neural_restore"));
  _require (count_denoisers (plain.imported.front ()) == 2);
  transfer_metadata (store, events, plain.imported, raw.imported.front (),
                     { .metadata = true }, true);
  _require (!effective_metadata (store, plain.imported.front ())
                 .contains ("neural_restore"));
}
