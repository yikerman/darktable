/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/dng_profile.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"

#include <exiv2/exiv2.hpp>

using namespace dt;
using dt::cases::check;

int
main ()
{
  auto file = Exiv2::ImageFactory::create (Exiv2::ImageType::jpeg);
  auto &tags = file->exifData ();
  input_facts facts{};
  const auto read = [&]
    {
      read_calibration (facts, *file);
      return facts.dng_noise;
    };
  check (!read ());
  tags["Exif.Image.NoiseProfile"] = "0.0001 0";
  check (!read ());
  tags["Exif.Image.NoiseProfile"] = "0.001 -0.00001";
  check (read ()
         == noise_profile{ { .001f, .001f, .001f },
                           { -1.e-5f, -1.e-5f, -1.e-5f } });
  auto &raw = tags["Exif.SubImage1.NoiseProfile"];
  raw = "0.1 0.2 0.3 0.4 0.5 0.6";
  check (read () == noise_profile{ { .1f, .3f, .5f }, { .2f, .4f, .6f } });
  raw = "0.1 0 0.2 0";
  check (!read ());
  raw = "0.1 0 0 0 0.5 0";
  check (!read ());
}
