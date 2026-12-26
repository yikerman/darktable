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
#include <limits>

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
profile_tags ()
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
  const auto tags = profile_tags ();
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

bytes
range (bool little, unsigned mode, float hint, unsigned version = 1)
{
  block out{ little };
  out.put (version, 2);
  out.put (mode, 2);
  out.put (std::bit_cast<std::uint32_t> (hint));
  return out.data;
}

void
range_tags (bool little)
{
  const auto read = [&] (bytes data)
    {
      calibration_tags extra;
      extra.range = std::move (data);
      return read_dcp (dcp_file (profile_tags (), little, extra)).hdr;
    };
  check (!read ({}));
  check (!read (range (little, 0, 1)));
  check (read (range (little, 1, 0)));
  check (read (range (little, 1, -1)));
  auto truncated = range (little, 1, 4);
  truncated.pop_back ();
  for (const auto &bad :
       { truncated, range (little, 0, 4), range (little, 2, 0),
         range (little, 1, 16, 2),
         range (little, 1, std::numeric_limits<float>::infinity ()) })
    check (refuses ([&] { read (bad); }));
}

image_buffer
apply (camera_profile profile, backend device, const image_buffer &input)
{
  // isolate the map from the camera and working-space matrices
  auto &look = std::get<camera_profile::look> (profile.colors);
  look.to_prophoto = look.to_working = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  const auto result = run_device (
      device, memory_budget (SIZE_MAX), {}, [&] (device_chain &chain)
        { return apply_profile (chain, input, profile); });
  check (result.stats.target == device && !result.stats.retry_code);
  return result.pixels;
}

// direct double-precision equations from DNG 1.7.1, p. 95
double
compress (double x)
{
  return x * (256 + x) / (256 * (1 + x));
}

double
expand (double x)
{
  return 16 * (8 * x - 8 + std::sqrt (64 * x * x - 127 * x + 64));
}

void
ranges (bool little, backend device)
{
  constexpr std::array<float, 9> levels{ 0,  1.e-5f, .25f, 1,    4,
                                         16, 32,     256,  1.e9f };
  auto image
      = image_buffer::allocate ({ 0, 0, int (levels.size ()), 1 },
                                { color_model::rgb, channel_role::alpha });
  // the middle channel distinguishes component encoding from encoding V alone
  for (int x = 0; x < int (levels.size ()); ++x)
    {
      const float high = levels[x];
      image (x, 0, 0) = high;
      image (x, 0, 1) = high / 2;
      image (x, 0, 2) = 0;
      image (x, 0, 3) = .625f;
    }
  auto tags = profile_tags ();
  for (bool hdr : { true, false })
    for (bool srgb : { false, true })
      for (int planes : { 1, 2 })
        {
          tags.map = table (.5f, planes, srgb);
          calibration_tags extra;
          extra.range = range (little, hdr, 1);
          const auto result = apply (bind (dcp_file (tags, little, extra), {}),
                                     device, image);
          for (int x = 0; x < int (levels.size ()); ++x)
            {
              const auto high = double (levels[x]);
              const bool compressed = hdr && planes > 1;
              const auto bright = compressed ? 1. : std::max (1., high);
              const double v = compressed ? compress (high) : high / bright;
              double corrected = .5 * v;
              if (planes > 1 && srgb)
                {
                  const double encoded
                      = v <= .0031308 ? 12.92 * v
                                      : 1.055 * std::pow (v, 1 / 2.4) - .055;
                  const double half = encoded / 2;
                  corrected = half <= .04045
                                  ? half / 12.92
                                  : std::pow ((half + .055) / 1.055, 2.4);
                }
              for (int c = 0; c < 3; ++c)
                {
                  const double before = image (x, 0, c);
                  const double inside
                      = compressed ? compress (before) : before / bright;
                  const double scaled = v > 0 ? corrected * inside / v : 0;
                  close (result (x, 0, c),
                         compressed ? expand (scaled) : scaled * bright,
                         high < 1.e-4 ? 1.e-9 : 5.e-5);
                }
              check (result (x, 0, 3) == .625f);
            }
        }
  // only the lookup coordinate saturates beyond the last value plane
  calibration_tags extra;
  extra.range = range (little, 1, 16);
  tags.map = table (1);
  tags.map->entries[11] = .5f;
  auto result
      = apply (bind (dcp_file (tags, little, extra), {}), device, image);
  for (int x = 0; x < int (levels.size ()); ++x)
    {
      const double v = compress (levels[x]);
      close (result (x, 0, 0), expand (v * (1 - .5 * std::min (1., v))),
             4.e-5);
    }

  constexpr std::array<rgba, 5> outside{ { { 1, -1, 0, .75f },
                                           { 4, -4, 0, .25f },
                                           { -1, -.1f, -2, 0 },
                                           { 1.e-7f, -.5f, 0, 1 },
                                           { -1, 0, -1, .5f } } };
  auto mixed = image_buffer::allocate ({ 0, 0, int (outside.size ()), 1 },
                                       image.format ());
  for (int x = 0; x < int (outside.size ()); ++x)
    std::ranges::copy (outside[x], &mixed (x, 0, 0));
  tags.map = table (1);
  result = apply (bind (dcp_file (tags, little, extra), {}), device, mixed);
  for (int x = 0; x < int (outside.size ()); ++x)
    for (int c = 0; c < 4; ++c)
      close (result (x, 0, c), outside[x][c], 1.e-5);
  tags.map = table (.5f);
  result = apply (bind (dcp_file (tags, little, extra), {}), device, mixed);
  close (result (0, 0, 0), expand (compress (1) * .5), 1.e-5);
  close (result (0, 0, 1), -expand (compress (1) * .5), 1.e-5);
}

decoded_image
embedded (const std::filesystem::path &path, const bytes &light,
          const bytes &dynamic = {})
{
  write_sensor (
      path, { input_kind::bayer, 32, true }, sensor_signal,
      [&] (TIFF *t)
        {
          static const TIFFFieldInfo fields[]{
            { 52533, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_UNDEFINED,
              FIELD_CUSTOM, 1, 1, const_cast<char *> ("IlluminantData1") },
            { 52551, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_UNDEFINED,
              FIELD_CUSTOM, 1, 1, const_cast<char *> ("ProfileDynamicRange") }
          };
          TIFFMergeFieldInfo (t, fields, std::size (fields));
          auto tags = profile_tags ();
          tags.white_xy = { .3457f, .3585f };
          write_dng_profile (t, tags, {});
          check (TIFFSetField (t, TIFFTAG_CALIBRATIONILLUMINANT1, 255));
          check (TIFFSetField (t, 52533, std::uint32_t (light.size ()),
                               light.data ()));
          if (!dynamic.empty ())
            check (TIFFSetField (t, 52551, std::uint32_t (dynamic.size ()),
                                 dynamic.data ()));
        });
  return decode_source (pinned_source::read (path).value ());
}

}
int
main (int argc, char **argv)
{
  const profile env;
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  for (bool little : { true, false })
    {
      if (argc == 1)
        {
          whites (little);
          range_tags (little);
        }
      ranges (little, target);
    }
  if (argc > 1)
    return 0;
  const auto file = env.output / "custom.dng";
  const auto photo = embedded (file, xy (true));
  check (photo.facts.dng && photo.facts.dng->profile);
  close (photo.facts.dng->profile->lights[0].temperature, 5001., 1.e-4);
  auto image = *initial_edit (photo);
  image.color.profile = DT_COLORSPACE_DNG_LOOK;
  const auto saved = encode_edit (valid (image));
  check (*decode_edit (saved) == image && matches (image, photo));
  check (refuses ([&] { embedded (file, xy (true, 0, 0)); }));
  check (refuses ([&] { embedded (file, xy (true), range (true, 2, 0)); }));
  const auto hdr = embedded (file, xy (true), range (true, 1, 4));
  check (hdr.facts.dng->profile->hdr);
  const camera_profile model (hdr.facts, { DT_COLORSPACE_DNG_LOOK }, {},
                              DT_COLORSPACE_LIN_REC2020, { 1, 1, 1, 1 });
  auto input = image_buffer::allocate (
      { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
  input (0, 0, 0) = input (0, 0, 3) = 1;
  input (0, 0, 1) = input (0, 0, 2) = 0;
  const auto output = apply (model, target, input);
  close (output (0, 0, 0), .33448822751319085, 1.e-5);
  auto choice = *initial_edit (hdr);
  choice.color.profile = DT_COLORSPACE_DNG_LOOK;
  revision_resources available;
  available.originals.emplace (hdr.source,
                               pinned_source::read (file).value ());
  const auto root = decode_edit (encode_edit (valid (choice)));
  const auto pixels
      = evaluate_photo (
            capture_request (root, available, { photo_bounds (*root, hdr) }),
            hdr)
            .pixels;
  check (std::isfinite (pixels (30, 30, 0)) && pixels (30, 30, 3) == 1);

  // the same profile as an owned asset and as calibration inside the image
  calibration_tags extra;
  extra.light[0] = 255;
  extra.data[0] = xy (true);
  extra.range = range (true, 1, 4);
  const pinned_asset asset (dcp_file (profile_tags (), true, extra));
  check_input_profile (asset, hdr.facts);
  available.assets.emplace (asset.id (), asset);
  choice.color = { DT_COLORSPACE_FILE, asset.id () };
  const auto external = decode_edit (encode_edit (valid (choice)));
  const auto rendered
      = evaluate_photo (capture_request (external, available,
                                         { photo_bounds (*external, hdr) }),
                        hdr)
            .pixels;
  for (int c = 0; c < 4; ++c)
    close (rendered (30, 30, c), pixels (30, 30, c), 1.e-5);
}
