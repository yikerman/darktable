/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/restore.hpp"
#include "codecs/ai/segmentation.hpp"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <source_location>

namespace
{
using namespace dt;
namespace fs = std::filesystem;

void
_require (bool ok,
          std::source_location where = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("inference test failed at "
                              + std::to_string (where.line ()));
}

void
_equal (const image_buffer &a, const image_buffer &b)
{
  const auto r = a.bounds ();
  _require (b.bounds () == r);
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        _require (std::abs (a (x, y, c) - b (x, y, c)) < 2e-6f);
}
}

int
main ()
{
  cases::profile paths;
  if (!ai::inference_available ())
    return 0;
  ai::preferences settings{ .enabled = true,
                            .folder = paths.home / "models",
                            .provider = "CPU" };
  auto model =
      [&] (const std::string &task, std::initializer_list<std::string> graphs)
    {
      auto dir = paths.home / task;
      fs::create_directory (dir);
      std::ofstream (dir / "config.json")
          << "{\"id\":\"" << task << "\",\"task\":\"" << task
          << R"(","arch":"segnext","attributes":{"input_size":32}})";
      for (auto &g : graphs)
        fs::copy_file (fs::path (DT_NETWORKS) / (g + ".onnx"),
                       dir / ((g == "blur" ? "model" : g) + ".onnx"));
      ai::install (settings.folder, dir);
      return ai::inference (settings, task);
    };
  auto denoise = model ("denoise", { "blur" });
  auto enlarge = model ("upscale", { "model_x2", "model_x4" });
  auto objects = model ("mask", { "encoder", "decoder" });
  auto bayer = model ("rawdenoise", { "model_bayer" });
  constexpr pixel_rect b{ 7, 11, 41, 35 };
  auto image
      = image_buffer::allocate (b, { color_model::rgb, channel_role::alpha });
  auto raw = image_buffer::allocate (
      b, { color_model::none, channel_role::sensor });
  for (int y = b.y; y < b.y + b.height; ++y)
    for (int x = b.x; x < b.x + b.width; ++x)
      {
        for (int i = 0; i < 3; ++i)
          image (x, y, i) = float ((x - 7) % 17) / 16.f;
        image (x, y, 3) = float (y) / 64;
        raw (x, y) = .25f;
      }
  auto tile = ai::restore (denoise, image, { .tile = 144 });
  _equal (tile, ai::restore (denoise, image, { .tile = 192 }));
  _require (std::abs (tile (15, 18, 3) - image (15, 18, 3)) < 1e-7f);
  _require (tile (24, 18, 1) > .05f && tile (24, 18, 1) < .4f);
  for (int scale : { 2, 4 })
    {
      auto up = ai::restore (enlarge, image, { .scale = scale, .tile = 48 });
      _equal (up,
              ai::restore (enlarge, image, { .scale = scale, .tile = 96 }));
      _require (up.bounds ().width == scale * b.width
                && up.bounds ().height == scale * b.height);
      _require (std::abs (up (b.x + scale * 13, b.y + scale * 7) - 13.f / 16)
                < 2.e-6f);
    }
  const input_facts f{ .decoder = image_decoder::bayer,
                       .full = b,
                       .active = b,
                       .cfa = { { 0, 1, 1, 2 } } };
  _equal (raw,
          ai::restore_bayer (bayer, raw, f, { 1, 1, 1, 1 }, { .tile = 80 }));
  std::array<ai::prompt, 1> points{ { { { 17, 15 }, true } } };
  auto coverage = ai::segment (objects, image, points);
  _require (coverage (18, 17) > .6f && coverage (18, 17) < 1);
  points.front ().include = false;
  _require (ai::segment (objects, image, points) (18, 17) == 0);
  auto stored = encode_raster (coverage);
  ai::remove (objects.package);
  _equal (coverage, decode_raster (stored));
}
