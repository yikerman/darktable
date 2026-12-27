/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/dng.h"
#include "codecs/input.h"
#include "runtime/hdr_alignment.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <fcntl.h>
#include <random>
#include <source_location>
#include <unistd.h>

namespace
{
using namespace dt;

void
_require (bool pass,
          std::source_location where = std::source_location::current ())
{
  if (!pass)
    throw std::runtime_error ("HDR bracket mismatch at "
                              + std::to_string (where.line ()));
}

void
_shift ()
{
  constexpr int n = 768;
  constexpr pixel_rect b{ 0, 0, n, n };
  const input_facts f{ .decoder = image_decoder::bayer,
                       .full = b,
                       .active = b,
                       .cfa = { { 0, 1, 1, 2 } },
                       .white = 16384 };
  const auto frame = [&] (int xshift, int yshift, int exposure)
    {
      auto pixels = sample_buffer<std::uint16_t>::allocate (
          b, { color_model::none, channel_role::sensor });
      std::mt19937 random (112);
      std::vector<int> pattern (n * n / 64);
      for (auto &v : pattern)
        v = int (random () % 3200) + 100;
      for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
          {
            auto signal = pattern[((y - yshift + n) % n / 8) * (n / 8)
                                  + (x - xshift + n) % n / 8];
            pixels (x, y) = std::uint16_t (signal * exposure);
          }
      return hdr_frame{ { {}, f, pixels },
                        { { "exposure", std::to_string (exposure) } } };
    };
  auto a = frame (0, 0, 1), bumped = frame (16, -8, 2);
  auto merge = [&] (bool align)
    {
      auto hdr = merge_hdr (2, [&] (auto i) { return i ? bumped : a; },
                            { .auto_align = align });
      double error = 0;
      for (int y = 28; y < n - 28; y += 8)
        for (int x = 28; x < n - 28; x += 8)
          error = std::max (error,
                            std::abs (double (hdr.mosaic (x, y))
                                      - a.original.raw () (x, y) / 16384.));
      return error;
    };
  _require (merge (false) > .05);
  _require (hdr_alignment_available () ? merge (true) < .00001
                                       : merge (true) > .05);
}
}

int
main ()
{
  dt::cases::profile paths;
  auto src = paths.home / "frame.dng";
  cases::write_sensor (src, { .kind = input_kind::bayer, .orientation = 6 },
                       [] (int, int) { return .125f; });
  auto a = decode_source (pinned_source::read (src).value ());
  cases::write_sensor (src, { .kind = input_kind::bayer, .orientation = 6 },
                       [] (int x, int) { return x < 30 ? 1.f : .5f; });
  auto b = decode_source (pinned_source::read (src).value ());
  auto frames = [&] (std::size_t i)
    { return hdr_frame{ i ? b : a, { { "exposure", i ? "4" : "1" } } }; };
  auto result = merge_hdr (2, frames);
  for (int x : { 4, 35, 64 })
    _require (std::abs (result.mosaic (x, 10) - .125f) < 1.e-6f);
  auto file = paths.output / "derived.dng";
  int fd = open (file.c_str (), O_CREAT | O_EXCL | O_RDWR, 0600);
  write_dng (fd, result.camera, result.mosaic, {},
             { { "iso", "400" },
               { "exposure", "0.125" },
               { "aperture", "4" },
               { "focal_length", "35" } });
  _require (close (fd) == 0);
  auto output = decode_source (pinned_source::read (file).value ());
  _require (output.facts.iso == 400);
  auto metadata = read_camera (pinned_source::read (file)->bytes ());
  _require (fact_number (metadata.at ("exposure")) == .125
            && fact_number (metadata.at ("aperture")) == 4
            && fact_number (metadata.at ("focal_length")) == 35);
  _require (!output.integer_mosaic () && output.facts.exif_orientation == 6
            && output.facts.white == 1);
  _require (output.facts.cfa.at (0, 0)
            == a.facts.cfa.at (a.facts.active.x, a.facts.active.y));
  _require (output.facts.xyz_to_camera == a.facts.xyz_to_camera
            && output.facts.as_shot_neutral == a.facts.as_shot_neutral);
  _require (std::abs (output.rgb () (3, 5) - .125f) < 1.e-6f);
  b.facts.exif_orientation = 1;
  try
    {
      merge_hdr (2, frames);
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }
  try
    {
      normalized_mosaic (output);
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }
  _shift ();
}
