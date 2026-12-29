/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/segmentation.hpp"
#include "core/work_queue.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <fstream>
#include <source_location>

namespace
{
using namespace dt;
namespace fs = std::filesystem;

void
_check (bool ok, std::source_location site = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("object selection failed at "
                              + std::to_string (site.line ()));
}
}

int
main ()
{
  cases::profile profile;
  if (!ai::inference_available ())
    return 0;
  ai::preferences config{ .enabled = true,
                          .folder = profile.home / "installed",
                          .provider = "CPU" };
  auto dir = profile.home / "source";
  fs::create_directory (dir);
  fs::copy_file (fs::path (DT_NETWORKS) / "../NEURAL/encoder.onnx",
                 dir / "encoder.onnx");
  auto install = [&] (const std::string &arch, const std::string &graph)
    {
      std::ofstream (dir / "config.json")
          << R"({"id":"object","task":"mask","arch":")" << arch
          << R"(","attributes":{"input_size":32}})";
      fs::copy_file (fs::path (DT_NETWORKS) / graph, dir / "decoder.onnx",
                     fs::copy_options::overwrite_existing);
      ai::install (config.folder, dir);
      return ai::inference (config, "mask");
    };
  const pixel_rect b{ 7, 11, 32, 24 };
  auto image
      = image_buffer::allocate (b, { color_model::rgb, channel_role::alpha });
  for (int y = b.y; y < b.y + b.height; ++y)
    for (int x = b.x; x < b.x + b.width; ++x)
      for (int c = 0; c < 4; ++c)
        image (x, y, c) = .5f;
  auto seg = install ("segnext", "feedback.onnx");
  ai::segmentation encoded (seg, image);
  std::vector<ai::prompt> prompts{ { { 15, 15 } } };
  auto value = [&] (ai::segmentation &selection)
    { return selection.decode (prompts) (17, 17); };
  // p = .6 + .2 * mean(labels) - previous / 8
  _check (std::abs (value (encoded) - .8f) < 1e-6f);
  prompts.push_back ({ { 30, 21 }, false });
  std::stop_source canceled;
  canceled.request_stop ();
  try
    {
      encoded.decode (prompts, canceled.get_token ());
      _check (false);
    }
  catch (const job_canceled &)
    {
    }
  _check (std::abs (value (encoded) - .6f) < 1e-6f);
  ai::segmentation other (seg, image);
  _check (std::abs (value (other) - .7f) < 1e-6f);
  prompts.resize (1);
  _check (std::abs (value (encoded) - .8f) < 1e-6f);
  auto sam = install ("sam2", "sam.onnx");
  _check (!encoded.matches (sam.package));
  ai::segmentation object (sam, image);
  _check (object.matches (sam.package));
  ai::remove (sam.package);
  // the higher-scoring plane has logit sum(labels)+1+previous+has_mask.
  // its low-resolution output is twice that logit
  auto sigmoid = [] (float x) { return 1.f / (1.f + std::exp (-x)); };
  _check (std::abs (value (object) - sigmoid (1)) < 1e-6f);
  prompts.push_back ({ { 30, 21 }, false });
  _check (std::abs (value (object) - sigmoid (4)) < 1e-6f);
  ai::segmentation small (install ("sam", "sam-small.onnx"), image);
  prompts.resize (1);
  _check (std::abs (value (small) - sigmoid (1)) < 1e-6f);
  prompts.push_back ({ { 30, 21 }, false });
  _check (std::abs (value (small) - sigmoid (3)) < 1e-6f);
  prompts.resize (1);
  // the additional positive peak and SAM corners contribute 1+2+3.
  // both masks fill the frame, so a third pass would be redundant
  _check (std::abs (object.select (prompts, { .passes = 3 }) (17, 17)
                    - sigmoid (10))
          < 1e-6f);
  _check (std::abs (encoded.select (prompts, { .passes = 3 }) (17, 17) - .7f)
          < 1e-6f);

  // the position graph returns .5 + sum(x + 32*y) / 4096 in local
  // coordinates. a threshold tie is interior but has no core, so the
  // first two passes disagree and must append (8,0), then (16,0)
  ai::segmentation order (install ("segnext", "position.onnx"), image);
  std::vector<ai::prompt> corner{ { { double (b.x), double (b.y) } } };
  _check (order.select (corner, { .passes = 3 }) (17, 17)
          == .5f + 24.f / 4096);
  // a negative click does not exclude a peak. both masks have a full
  // core so the third pass must stop after the second (8,0)
  corner.push_back ({ { double (b.x + 8), double (b.y) }, false });
  _check (order.select (corner, { .passes = 3 }) (17, 17)
          == .5f + 16.f / 4096);

  auto islands = install ("segnext", "../NEURAL/decoder.onnx");
  for (int y = 0; y < b.height; ++y)
    for (int x = 0; x < b.width; ++x)
      {
        const bool left = x >= 2 && x < 5 && y >= 2 && y < 10;
        const bool right = x >= 20 && x < 30 && y >= 2 && y < 12;
        const bool bridge = y == 6 && x >= 5 && x < 20;
        for (int c = 0; c < 3; ++c)
          image (x + b.x, y + b.y, c) = left || right ? 1.f
                                        : bridge      ? .04f
                                                      : 0.f;
      }
  ai::segmentation regions (islands, image);
  auto pick = [&] (std::vector<ai::prompt> clicks)
    { return regions.select (clicks, { .passes = 1 }); };
  // an edge click picks the nearest core. equal distances go to the first
  auto a = pick ({ { { 12, 17 } } });
  _check (a (10, 15) > .99f && a (19, 17) > .2f && a (20, 17) == 0
          && a (32, 17) == 0);
  // with no hit the largest component survives
  auto largest = pick ({ { { 8, 12 } } });
  _check (largest (10, 15) == 0 && largest (32, 17) > .99f);
  auto both = pick ({ { { 10, 15 } }, { { 32, 17 } } });
  _check (both (10, 15) > .99f && both (32, 17) > .99f);
  const pixel_rect native{ 4, 8, 64, 48 };
  auto saved = decode_raster (ai::object_raster (both, native));
  _check (saved.bounds () == native && saved.grid () == sample_grid{});
  // a step at input column 2 falls between native columns 3 and 4
  _check (std::abs (saved (7, 20) - .25f) < 1e-6f);
  _check (std::abs (saved (8, 20) - .75f) < 1e-6f);
  _check (ai::selected (both, .9f));
  _check (!ai::selected (both, 1.f));

  // at 2x the two adjacent pixels would mix .25 and .75 without
  // joint bilateral upsampling. their guide codes differ by ten sigmas
  auto edge = image_buffer::allocate (native, image.format ());
  for (int y = 0; y < native.height; ++y)
    for (int x = 0; x < native.width; ++x)
      for (int c = 0; c < 4; ++c)
        edge (native.x + x, native.y + y, c) = x < 32 ? 0.f : 1.f;
  ai::segmentation another (islands, edge);
  prompts.resize (1);
  auto step = another.decode (prompts);
  _check (step (35, 15) < 1e-6f && step (36, 15) > .999999f);
  _check (pick ({ { { 10, 15 } } }) (10, 15) > .99f);
}
