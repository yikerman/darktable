/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "codecs/encoders/dng.h"
#include "codecs/input.h"
#include "ops/denoiseprofile/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/settings.h"
#include "ops/rawdenoise/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/photo.h"
#include "runtime/point.h"
#include "session/jobs/derived_images.hpp"
#include "session/prepare_import.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <source_location>
#include <unistd.h>

namespace
{
using namespace dt;
namespace fs = std::filesystem;

void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("raw restoration failed at "
                              + std::to_string (at.line ()));
}

void
_reject (auto run)
{
  try
    {
      run ();
    }
  catch (const std::exception &)
    {
      return;
    }
  throw std::runtime_error ("restoration should have failed");
}

void
_linear (const fs::path &file)
{
  const pixel_rect full{ 0, 0, 161, 139 };
  const input_facts f{ .decoder = image_decoder::linear_raw,
                       .full = full,
                       .active = { 3, 1, 151, 133 },
                       .exif_orientation = 6,
                       .make = "test",
                       .model = "test camera",
                       .black = { 64, 128, 192, 128 },
                       .white = 4160,
                       .as_shot_neutral = std::array{ .5f, 1.f, .75f },
                       .xyz_to_camera = std::array{ .5f, 0.f, 0.f, 0.f, 1.f,
                                                    0.f, 0.f, 0.f, .25f } };
  auto pixels = sample_buffer<std::uint16_t>::allocate (
      full, { color_model::rgb, channel_role::padding });
  for (int y = 0; y < full.height; ++y)
    for (int x = 0; x < full.width; ++x)
      {
        for (int c = 0; c < 3; ++c)
          pixels (x, y, c) = std::uint16_t (
              f.black[c] + (f.white - f.black[c]) * (c + 1) / 8);
        pixels (x, y, 3) = 0;
      }
  pixels (33, 32, 1) = 5000;
  pixels (35, 32, 0) = 0;
  int fd = open (file.c_str (), O_CREAT | O_RDWR | O_EXCL, 0600);
  write_dng (fd, f, pixels);
  _check (!close (fd));
}

image_buffer
_prepare (const document_data &doc, bool camera_matrix)
{
  const auto frame = decode_original (*doc.root, doc.resources);
  edit input = *doc.root;
  input.stack.erase (input.stack.begin () + 1, input.stack.end ());
  input.working = DT_COLORSPACE_LIN_REC709;
  if (!camera_matrix)
    input.color.profile = input.working;
  const auto request
      = capture_request (checked (validate_order (input)), doc.resources,
                         { .region = photo_bounds (input, frame) });
  return evaluate_photo (request, frame).pixels;
}

float
_error (const image_buffer &preview, const document_data &doc)
{
  const auto frame = decode_original (*doc.root, doc.resources);
  const auto r = photo_bounds (*doc.root, frame);
  _check (r == preview.bounds ());
  auto request = capture_request (doc.root, doc.resources, { .region = r });
  auto evaluated = evaluate_photo (request, frame);
  const auto expected = on_host (
      [&] (device_chain &chain)
        {
          return change_space (chain, evaluated.pixels, doc.root->working,
                               DT_COLORSPACE_LIN_REC709);
        });
  float max_error = 0;
  for (int y = 0; y < r.height; ++y)
    for (int x = 0; x < r.width; ++x)
      for (int c = 0; c < 3; ++c)
        {
          const auto delta = std::abs (expected (x, y, c) - preview (x, y, c));
          _check (std::isfinite (delta));
          max_error = std::max (max_error, delta);
        }
  return max_error;
}
}

int
main ()
{
  cases::profile paths;
  catalog_store catalog (paths.database);
  edit_events events;
  const auto dir = paths.output;
  const auto linear = dir / "linear.dng", xtrans = dir / "xtrans.dng",
             four = dir / "four.dng", mono = dir / "mono.dng";
  _linear (linear);
  cases::write_sensor (
      xtrans, { input_kind::xtrans, 16, false, 6 },
      [] (int, int) { return .125f; },
      [] (TIFF *t)
        {
          constexpr std::array<std::uint16_t, 2> repeat{ 6, 6 };
          constexpr std::array neutral{ .5f, 1.f, .75f };
          TIFFSetField (t, TIFFTAG_CFAREPEATPATTERNDIM, repeat.data ());
          TIFFSetField (t, TIFFTAG_CFAPATTERN, 36, cases::fuji.data ());
          TIFFSetField (t, TIFFTAG_ASSHOTNEUTRAL, 3, neutral.data ());
        });
  cases::write_sensor (
      four, { input_kind::four_color, 32, true, 1 },
      [] (int x, int y)
        {
          // a D65 patch at .25, from the four matrix rows in
          // RAW_LAYOUT/fixtures.h
          constexpr std::array gain{ 1.11056f, 1.f, .69598f, .79620f };
          constexpr std::array pattern{ 0, 1, 3, 2 };
          return .25f / gain[pattern[((x + 1) & 1) + 2 * ((y + 1) & 1)]];
        });
  cases::write_sensor (mono, { input_kind::monochrome });
  std::array files{ prepare_import (linear), prepare_import (xtrans),
                    prepare_import (four), prepare_import (mono) };
  auto ids = import_photos (catalog, events, files);
  auto inputs = capture_originals (catalog, ids);
  restore_settings settings{ .ai = { .enabled = false,
                                     .folder = paths.home / "models",
                                     .provider = "CPU" },
                             .raw = true };
  auto run = [&] (int i)
    { return derive_images (catalog, { &inputs[i], 1 }, settings); };
  _reject ([&] { run (0); });
  settings.ai.enabled = true;
  _reject ([&] { run (0); });
  const auto pack = paths.home / "pack";
  fs::create_directory (pack);
  std::ofstream (pack / "config.json")
      << R"({"id":"raw","task":"rawdenoise","attributes":{"input_sizes":[128],"model_linear":{"input_kind":"linear_v1"},"model_xtrans":{"input_kind":"xtrans_v1","input_colorspace":"camRGB","target_mean":null,"output_scale":"absolute"}}})";
  const auto add = [&] (const char *name)
    {
      fs::copy_file (fs::path (DT_NETWORKS) / name, pack / name);
      return ai::install (settings.ai.folder, pack);
    };
  add ("model_linear.onnx");
  if (!ai::inference_available ())
    {
      _reject ([&] { run (0); });
      return 0;
    }
  _reject ([&] { run (3); });
  const auto fallback = run (1);
  auto dng = [&] (const derived_result &result)
    {
      return decode_source (
          pinned_source::read (result.files.front ()).value ());
    };
  _check (std::abs (dng (fallback).rgb () (37, 35, 0) - 8192.f) <= 1);
  auto installed = add ("model_xtrans.onnx");
  const auto dedicated = run (1);
  auto x = dng (dedicated);
  _check (x.facts.kind () == input_kind::linear_raw && !x.facts.xtrans
          && x.facts.exif_orientation == 6);
  for (int c = 0; c < 3; ++c)
    {
      constexpr std::array values{ .25f, .375f, .3125f };
      _check (std::abs (x.rgb () (37, 35, c) - 65535.f * values[c]) <= 1);
    }
  const auto x_preview = preview_restoration (catalog, inputs[1], settings);
  _check (_error (x_preview.after,
                  read_document (catalog, dedicated.imported.front ()))
          < 2e-6f);
  auto linear_doc = read_document (catalog, ids.front ());
  auto edited = *linear_doc.root;
  const auto adjust = [] (edit &image)
    {
      auto &highlights = cases::step<ops::highlights_settings> (image).params;
      _check (highlights.as<ops::highlights_settings> ().mode
              == ops::highlight_method::opposed);
      cases::set (highlights, &ops::highlights_settings::mode,
                  ops::highlight_method::clip);
      cases::set (highlights, &ops::highlights_settings::clip, .625f);
      cases::set (cases::step<exposure_settings> (image).params,
                  &exposure_settings::ev, -1.f);
    };
  adjust (edited);
  linear_doc.root = checked (validate_order (std::move (edited)));
  document_session live (linear_doc);
  inputs[0].live = live.capture_save ();
  auto preview = preview_restoration (catalog, inputs[0], settings);
  const auto normalized = run (0);
  auto restored = dng (normalized);
  _check (restored.facts.full == pixel_rect{ 0, 0, 151, 133 }
          && restored.facts.active == restored.facts.full);
  _check (restored.facts.black == std::array<float, 4>{}
          && restored.facts.white == 65535
          && restored.facts.exif_orientation == 6);
  _check (restored.rgb () (30, 31, 1) == 40959
          && restored.rgb () (32, 31, 0) == 0);
  for (int c = 0; c < 3; ++c)
    _check (restored.rgb () (50, 32, c) == 8192 * (c + 1));
  auto projected = run (2);
  auto combined = dng (projected);
  _check (combined.facts.kind () == input_kind::linear_raw
          && !combined.facts.fourth && combined.facts.as_shot_neutral);
  const auto &n = *combined.facts.as_shot_neutral;
  std::cout << "projected neutral " << n[0] << " " << n[1] << " " << n[2]
            << " codes " << combined.rgb () (41, 35, 0) << " "
            << combined.rgb () (41, 35, 1) << " "
            << combined.rgb () (41, 35, 2) << "\n"
            << std::flush;
  _check (std::abs (n[0] - 1) < .001f && std::abs (n[1] - .1706f) < .001f
          && std::abs (n[2] - .636f) < .001f);
  for (int c = 0; c < 3; ++c)
    _check (std::abs (combined.rgb () (41, 35, c) - 16384) < 15);
  const auto patch
      = _prepare (read_document (catalog, projected.imported.front ()), true);
  std::cout << "D65 patch after reopen " << patch (41, 35, 0) << " "
            << patch (41, 35, 1) << " " << patch (41, 35, 2) << '\n';
  for (int i = 0; i < 3; ++i)
    _check (std::abs (patch (41, 35, i) - .25f) < .0003f);
  settings.parameters.strength = 0;
  _check (dng (run (1)).rgb () (37, 35, 0) == 8192);
  std::stop_source stop;
  try
    {
      derive_images (catalog, { inputs.data (), 2 }, settings,
                     stop.get_token (),
                     [&] (auto, auto) { stop.request_stop (); });
      return 1;
    }
  catch (const job_canceled &)
    {
    }
  _check (!fs::exists (dir / "linear_raw-denoise_01.dng"));
  for (const auto &[i, name] :
       { std::pair{ 1, "model_xtrans.onnx" }, { 0, "model_linear.onnx" } })
    {
      const auto selected = settings.ai.folder / "raw" / name;
      std::ofstream (selected, std::ios::app) << "changed";
      _reject ([&] { run (i); });
      fs::copy_file (pack / name, selected,
                     fs::copy_options::overwrite_existing);
    }

  const recipe_options rule{ .automatic = true,
                             .conditions = { { "make", "test" },
                                             { "model", "*camera" },
                                             { "kind", "raw" } } };
  save_preset (
      catalog, "noise",
      { ops::denoiseprofile_settings{ .strength = .6f }, { "strength" } }, {},
      rule);
  save_preset (
      catalog, "spots",
      { ops::rawdenoise_settings{ .threshold = .07f }, { "threshold" } }, {},
      rule);
  fs::copy_file (pack / "model_xtrans.onnx", pack / "model_linear.onnx",
                 fs::copy_options::overwrite_existing);
  std::ofstream (pack / "config.json")
      << R"({"id":"raw","task":"rawdenoise","attributes":{"input_sizes":[128],"model_linear":{"output_scale":"absolute","target_mean":null}}})";
  installed = ai::install (settings.ai.folder, pack);
  settings.parameters.strength = 1;
  settings.mark_output = false;
  const auto plain = run (0);
  const auto plain_doc = read_document (catalog, plain.imported.front ());
  _check (cases::step<ops::denoiseprofile_settings> (*plain_doc.root)
              .params.as<ops::denoiseprofile_settings> ()
              .strength
          == .6f);
  const auto biased = dng (plain);
  // Rec.2020 (1,1,1) is D65. The reverse transform multiplies by the
  // camera diagonal and undoes the white balance after the graph's +.25
  constexpr std::array white{ .95045593f, 1.f, 1.08905775f };
  constexpr std::array diagonal{ .5f, 1.f, .25f }, neutral{ .5f, 1.f, .75f };
  for (int c = 0; c < 3; ++c)
    _check (std::abs (biased.rgb () (43, 41, c)
                      - 65535
                            * ((c + 1) / 8.f
                               + .25f * white[c] * diagonal[c] * neutral[c]))
            <= 1);
  settings.mark_output = true;
  const auto tagged = run (0);
  const auto tagged_doc = read_document (catalog, tagged.imported.front ());
  _check (std::ranges::none_of (
      tagged_doc.root->stack, [] (const instance &item)
        { return operation (item.params.name).sensor_denoise; }));
  ai::remove (installed);
  _reject ([&] { run (0); });
  auto reopened = read_document (catalog, normalized.imported.front ());
  const auto signal = _prepare (reopened, false);
  constexpr std::array gains{ 2. * DT_D65_Y / DT_D65_X, 1.,
                              4. * DT_D65_Y / (1. - DT_D65_X - DT_D65_Y) };
  for (int c = 0; c < 3; ++c)
    _check (std::abs (signal (45, 60, c) - 8192 * (c + 1) * gains[c] / 65535.)
            < 1e-6);
  auto next = *reopened.root;
  _check (std::ranges::none_of (next.stack,
                                [] (const instance &i)
                                  {
                                    return operation (i.params.name)
                                               .formats (
                                                   input_kind::linear_raw)
                                               .reads
                                           == picture::mosaic;
                                  }));
  adjust (next);
  reopened.root = checked (validate_order (std::move (next)));
  const auto error = _error (preview.after, reopened);
  std::cout << "preview vs reopened max abs error " << error << "\n"
            << std::flush;
  _check (error < 2e-6f);
}
