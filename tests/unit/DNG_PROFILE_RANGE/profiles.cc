/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/dng_profile.h"
#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "runtime/camera_profile.h"
#include "runtime/device.h"
#include "runtime/photo.h"
#include "tests/unit/COLOR_BOUNDARY/camera.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <bit>
#include <cmath>

using namespace dt;
using namespace dt::cases;

namespace
{
using bytes = std::vector<std::uint8_t>;
struct block
{
  bool little;
  bytes data{};
  void
  put (std::uint32_t value, int n = 4)
  {
    for (int i = 0; i < n; ++i)
      data.push_back (std::uint8_t (value >> (8 * (little ? i : n - 1 - i))));
  }
  void
  ratio (std::uint32_t value, std::uint32_t denominator = 1)
  {
    put (value);
    put (denominator);
  }
};

bytes
xy (bool little, unsigned x = 3457, unsigned y = 3585)
{
  block out{ little };
  out.put (0, 2);
  out.ratio (x, 10000);
  out.ratio (y, 10000);
  return out.data;
}

bytes
spectrum (bool little, unsigned start, unsigned step,
          std::initializer_list<unsigned> samples)
{
  block out{ little };
  out.put (1, 2);
  out.put (samples.size ());
  out.ratio (start);
  out.ratio (step);
  for (auto power : samples)
    out.ratio (power);
  return out.data;
}

hue_sat
table (float value, int planes = 2, bool encoded = false)
{
  hue_sat result{ 1, 2, planes, encoded, {} };
  for (int i = 0; i < planes; ++i)
    result.entries.insert (result.entries.end (), { 0, 1, 1, 0, 1, value });
  return result;
}

dng_tags
chart ()
{
  dng_tags tags;
  tags.color_a = tags.color_d65 = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  tags.forward_a.reset ();
  tags.forward_d65.reset ();
  tags.calibration_a = tags.calibration_d65 = tags.color_a;
  tags.balance = { 1, 1, 1 };
  tags.map = table (.5f);
  return tags;
}

camera_profile
bind (const bytes &data, input_facts facts)
{
  const pinned_asset profile (data);
  return { facts,
           { DT_COLORSPACE_FILE, profile.id () },
           { { profile.id (), profile } },
           DT_COLORSPACE_LIN_REC2020,
           { 1, 1, 1, 1 } };
}

void
whites (bool little)
{
  const auto tags = chart ();
  for (std::size_t slot = 0; slot < 3; ++slot)
    {
      calibration_tags extra;
      extra.light = { 17, 21, 22 };
      extra.third = table (.25f);
      extra.light[slot] = 255;
      extra.data[slot] = xy (little);
      const auto file = dcp_file (tags, little, extra);
      const auto profile = read_dcp (file);
      check (profile.lights.size () == 3);
      close (profile.lights[slot].temperature, 5001., 1.e-4);
      input_facts facts{};
      facts.decoder = image_decoder::bayer;
      const auto white = light (.3457, .3585);
      facts.as_shot_neutral = { float (white[0]), 1, float (white[2]) };
      const auto model = bind (file, facts);
      const auto &look = std::get<camera_profile::look> (model.colors);
      close ((*look.map) (2, 1, 0, 0), slot == 2 ? .25 : .5, 1.e-5);
      extra.data[slot].clear ();
      check (refuses ([&] { read_dcp (dcp_file (tags, little, extra)); }));
    }

  calibration_tags triple;
  triple.light = { 17, 21, 255 };
  triple.data[2] = xy (little);
  check (refuses ([&] { read_dcp (dcp_file (tags, little, triple)); }));
  triple.third = tags.map;
  triple.data[2] = xy (little, 3127, 3290);
  check (refuses ([&] { read_dcp (dcp_file (tags, little, triple)); }));
  triple.light[2] = 22;
  triple.data[2] = { 1 };
  check (read_dcp (dcp_file (tags, little, triple)).lights.size () == 3);
  const auto read = [&] (bytes data)
    {
      calibration_tags extra;
      extra.light[0] = 255;
      extra.data[0] = std::move (data);
      return read_dcp (dcp_file (tags, little, extra))
          .lights.front ()
          .temperature;
    };
  // CIE XYZ 1931, 1 nm. single nonzero sample at each end and at 555 nm
  close (read (spectrum (little, 359, 1, { 0, 1, 0 })), 1962.17718, 1.e-6);
  close (read (spectrum (little, 829, 1, { 0, 1, 0 })), 3051.03024, 1.e-6);
  close (read (spectrum (little, 554, 1, { 0, 1, 0 })), 5443.42117, 1.e-6);
  close (read (spectrum (little, 420, 100, { 1, 2, 3, 8 })), 3258.88305,
         1.e-6);
  close (read (spectrum (little, 350, 1, { 0, 1 })), 5459.80176, 1.e-6);
  auto truncated = spectrum (little, 400, 10, { 1, 2, 3 });
  truncated.pop_back ();
  auto broken = xy (little);
  std::fill_n (broken.begin () + 6, 4, 0);
  for (auto bad :
       { broken, truncated, xy (little, 5000, 7000), xy (little, 2000, 0),
         bytes{ 2, 2 }, spectrum (little, 400, 0, { 2, 3 }),
         spectrum (little, 400, 5, { 2 }),
         spectrum (little, 400, 5, { 0, 0 }) })
    check (refuses ([&] { read (bad); }));
}

decoded_image
embedded (const std::filesystem::path &path, const bytes &light)
{
  write_sensor (
      path, { input_kind::bayer, 32, true }, sensor_signal,
      [&] (TIFF *t)
        {
          static const TIFFFieldInfo fields[]{
            { 52533, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_UNDEFINED,
              FIELD_CUSTOM, 1, 1, const_cast<char *> ("IlluminantData1") }
          };
          TIFFMergeFieldInfo (t, fields, std::size (fields));
          auto tags = chart ();
          tags.white_xy = { .3457f, .3585f };
          write_dng_profile (t, tags, {});
          check (TIFFSetField (t, TIFFTAG_CALIBRATIONILLUMINANT1, 255));
          check (TIFFSetField (t, 52533, std::uint32_t (light.size ()),
                               light.data ()));
        });
  return decode_source (pinned_source::read (path).value ());
}

}
int
main ()
{
  const profile env;
  for (bool little : { true, false })
    whites (little);
  const auto file = env.output / "custom.dng";
  const auto photo = embedded (file, xy (true));
  check (photo.facts.dng && photo.facts.dng->profile);
  close (photo.facts.dng->profile->lights[0].temperature, 5001., 1.e-4);
  auto image = *initial_edit (photo);
  image.color.profile = DT_COLORSPACE_DNG_LOOK;
  const auto saved = encode_edit (valid (image));
  check (*decode_edit (saved) == image && matches (image, photo));
  check (refuses ([&] { embedded (file, xy (true, 0, 0)); }));
}
