/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/revision.h"
#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "ops/exposure/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

using namespace dt;
namespace fs = std::filesystem;

static bool
_rejects (auto call)
{
  try
    {
      call ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

static asset_reference
_reference (const fs::path &path)
{
  return { path, pinned_asset::read (path).value ().id () };
}

static int
_assets (const cases::profile &paths)
{
  const auto lut = paths.home / "film.cube";
  const auto font = paths.home / "font.ttc";
  const auto model = paths.home / "graph.onnx";
  const auto config = paths.home / "config.json";
  std::ofstream (lut) << "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n";
  std::ofstream (font) << "font collection";
  fs::copy_file (fs::path (DT_MODEL_FIXTURE) / "model.onnx", model);
  fs::copy_file (fs::path (DT_MODEL_FIXTURE) / "config.json", config);

  const auto graph = _reference (model), face = _reference (font);
  const asset_manifest files{ { "lut", _reference (lut) },
                              { "settings", _reference (config) } };
  auto label = std::string ("étude");
  const auto text = bind_text (label, face, 2);
  const auto captured = bind_pack (files);
  const std::array active{ inference_provider{ "CPU", "1.26", 0 } };
  const auto inference = bind_model (graph, active.front (), active,
                                     { { "settings", _reference (config) } });
  if (!_rejects ([&] { bind_model (graph, { "CPU", "1.25", 0 }, active); })
      || !_rejects ([&] { bind_model (graph, { "CPU", "1.26", 1 }, active); })
      || !_rejects ([&] { bind_model (graph, { "CUDA", "1.26", 0 }, active); })
      || !_rejects ([&] { bind_text ("\xff", face); }))
    return 1;
  label.clear ();
  std::ofstream (lut) << "replacement";
  std::ofstream (model) << "replacement";
  if (!_rejects ([&] { bind_pack (files); })
      || !_rejects ([&] { bind_model (graph, active.front (), active); }))
    return 2;
  for (const auto &path : { font, model, config, lut })
    fs::remove (path);
  if (!_rejects ([&] { bind_text ("must not substitute", face); })
      || !_rejects ([&] { bind_asset (graph); }))
    return 3;
  if (text.utf8 != "étude" || text.face != 2
      || text.font.id () != face.expected
      || captured.at ("lut").id () != files.at ("lut").expected
      || inference.files.at ("settings").id ()
             != files.at ("settings").expected
      || inference.graph.id () != graph.expected
      || inference.provider != active.front ())
    return 4;
  return 0;
}

static int
_raster ()
{
  constexpr sample_format scalar{ color_model::none, channel_role::coverage };
  constexpr pixel_rect bounds{ -1, 13, 3, 2 };
  constexpr sample_grid grid{ .625, 1.25, -3.5 };
  auto samples = std::make_shared<float[]> (10);
  auto layer = image_buffer::borrow (samples, 10, 7, bounds, scalar, grid);
  layer (-1, 13) = .28125f;
  layer (0, 13) = .99999994f;
  layer (1, 13) = 1;
  layer (-1, 14) = 0;
  layer (0, 14) = -0.f;
  layer (1, 14) = .1f;
  const auto asset = encode_raster (layer);
  if (!_rejects (
          [&]
            {
              encode_raster (image_buffer::allocate (
                  bounds, { color_model::none, channel_role::sensor }));
            }))
    return 14;
  samples[3] = .375f;
  if (encode_raster (layer).id () != asset.id ())
    return 5;
  const auto result = decode_raster (asset);
  if (result.format () != scalar || result.bounds () != bounds
      || result.grid () != grid || encode_raster (result).id () != asset.id ())
    return 6;
  const auto window = decode_raster (asset, pixel_rect{ 0, 14, 2, 1 });
  const auto cropped = layer.crop ({ 0, 14, 2, 1 });
  if (encode_raster (cropped).id () != encode_raster (window).id ())
    return 15;
  if (window (1, 14) != .1f || !std::signbit (window (0, 14)))
    return 7;
  if (!_rejects ([&] { decode_raster (asset, pixel_rect{ 0, 14, 3, 1 }); })
      || !_rejects (
          [&] { decode_raster (pinned_asset (asset.bytes ().subspan (1))); }))
    return 8;

  for (float bad : { -1.f, 1.01f, std::numeric_limits<float>::quiet_NaN () })
    {
      layer (1, 14) = bad;
      if (!_rejects ([&] { encode_raster (layer); }))
        return 9;
      std::vector<std::uint8_t> corrupt (asset.bytes ().begin (),
                                         asset.bytes ().end ());
      std::memcpy (corrupt.data () + corrupt.size () - sizeof (float), &bad,
                   sizeof (float));
      if (!_rejects ([&] { decode_raster (pinned_asset (corrupt)); }))
        return 10;
    }
  return 0;
}

int
main ()
{
  cases::profile paths;
  if (int error = _assets (paths))
    return error;
  if (int error = _raster ())
    return error;

  const auto file = paths.home / "chart.tif";
  cases::write_chart (file);
  constexpr pixel_rect bounds{ 0, 0, 5, 3 };
  constexpr instance_id producer{ 1 };
  constexpr mask_id selected{ 1 };
  edit_events events;
  revision_id head;
  {
    catalog_store store (paths.database);
    const auto version
        = *find_version (store, import_source (store, events, file));
    auto plane = image_buffer::allocate (
        bounds, { color_model::none, channel_role::coverage });
    for (int y = 0; y < 3; ++y)
      for (int x = 0; x < 5; ++x)
        plane (x, y) = ((x + y) % 5) * .25f;

    const auto raster = encode_raster (plane);
    edit image{};
    image.working = DT_COLORSPACE_LIN_REC709;
    image.source = version.source;
    image.stack = { { producer, exposure_settings{ 1 }, true, selected } };
    image.masks.emplace (selected, mask{ producer, raster.id () });
    revision_resources resources;
    resources.originals.emplace (version.source, pinned_source::read (file));
    resources.assets.emplace (raster.id (), raster);
    head = save_revision (store, events, version, cases::valid (image),
                          resources)
               .value ();
  }

  auto reopened = catalog_store::read_only (paths.database);
  const auto document = load_revision (reopened, head);
  if (document.resources.assets.size () != 1)
    return 11;
  render_options options{ bounds };
  options.plane = selected;
  const auto request
      = capture_request (document.root, document.resources, options);
  const auto original = decode_source (
      request->original (), decode_quality::full, DT_COLORSPACE_LIN_REC709);
  const auto full = evaluate_photo (request, original);
  const auto tiled
      = evaluate_tiled (request, original, memory_budget (1 << 20), { 2, 1 });
  for (const auto *image : { &full, &tiled })
    for (int y = 0; y < 3; ++y)
      for (int x = 0; x < 5; ++x)
        {
          const float amount = ((x + y) % 5) * .25f;
          if (!image->plane || (*image->plane) (x, y) != amount)
            return 12;
          for (int c = 0; c < 4; ++c)
            if (image->pixels (x, y, c)
                != cases::chart[y * 5 + x][c] * (c == 3 ? 1 : 1 + amount))
              return 13;
        }
}
