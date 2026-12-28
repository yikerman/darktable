/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "codecs/input.h"
#include "fixtures.h"
#include "ir/edit_codec.h"
#include "ir/edit_order.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/edit.h"
#include "ops/highlights/settings.h"
#include "runtime/analysis.h"
#include "runtime/cache.h"
#include "runtime/camera.h"
#include "runtime/operation.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <numeric>

#include <cmath>
#include <cstdio>
#include <source_location>
#include <string_view>

using namespace dt;

namespace dt
{
extern const decoder rawspeed_decoder;
}

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (value)
    return;
  std::fprintf (stderr, "failed line %u\n", at.line ());
  std::abort ();
}

static void
_close (double actual, double expected, double eps = .00001,
        std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= eps))
    std::fprintf (stderr, "actual %g expected %g\n", actual, expected);
  _check (std::abs (actual - expected) <= eps, at);
}

static void
_rejects (auto fn, std::source_location at = std::source_location::current ())
{
  try
    {
      fn ();
    }
  catch (const std::invalid_argument &)
    {
      return;
    }
  _check (false, at);
}

static void
_same (const image_buffer &a, const image_buffer &b, float eps)
{
  const auto r = a.bounds ();
  _check (r == b.bounds () && a.format () == b.format ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < 4; ++c)
        _close (a (x, y, c), b (x, y, c), c == 3 ? 0 : eps);
}

// DNG lists the levels from the active origin, which has an odd row and column
static std::array<float, 4>
_absolute (std::array<float, 4> black)
{
  return { black[3], black[2], black[1], black[0] };
}

static void
_site_levels (const std::filesystem::path &path, bool masked)
{
  using namespace cases;
  const auto supplied = _absolute (integer_black);
  const auto signal = [&] (int x, int y)
    {
      if (!masked || x >= 2)
        return sensor_signal (x, y);
      // center of the integer code bin in the two masked columns
      const auto base = supplied[x + 2 * (y % 2)];
      const float dark = y % 2 ? 120 : 80;
      return (dark + .5f - base) / (integer_white - base);
    };
  // the crop and EXIF rotation leave the four sensor sites in place
  write_sensor (
      path, { input_kind::bayer, 16, false, 6 }, signal,
      [&] (TIFF *t)
        {
          constexpr std::array<std::uint32_t, 4> active{ 0, 2, sensor_height,
                                                         sensor_width };
          constexpr std::array<float, 2> origin{ 1, 1 }, size{ 87, 81 };
          TIFFSetField (t, TIFFTAG_ACTIVEAREA, active.data ());
          TIFFSetField (t, TIFFTAG_DEFAULTCROPORIGIN, origin.data ());
          TIFFSetField (t, TIFFTAG_DEFAULTCROPSIZE, size.data ());
          if (masked)
            {
              constexpr std::array<std::uint32_t, 4> margin{ 0, 0,
                                                             sensor_height,
                                                             2 };
              TIFFUnsetField (t, TIFFTAG_BLACKLEVEL);
              TIFFUnsetField (t, TIFFTAG_BLACKLEVELREPEATDIM);
              TIFFSetField (t, TIFFTAG_MASKEDAREAS, 4, margin.data ());
            }
          else
            TIFFSetField (t, TIFFTAG_BLACKLEVEL, 4, supplied.data ());
        });
  const auto file = present (pinned_source::read (path));
  // bypass the TIFF reader for this uncompressed DNG
  const auto decoded = rawspeed_decoder.read ({ file, {}, {}, {} });
  const auto &f = decoded.facts;
  const auto expected
      = masked ? std::array{ 80.f, 80.f, 120.f, 120.f } : supplied;
  _check (f.backend == raw_backend::rawspeed && f.exif_orientation == 6
          && f.active == pixel_rect{ 3, 1, 87, 81 } && f.black == expected);
  const auto normalized = cases::normalized (decoded);
  for (int y : { 1, 2 })
    for (int x : { 3, 4 })
      {
        const auto base = expected[x % 2 + 2 * (y % 2)];
        _close (normalized (x, y),
                (decoded.raw () (x, y) - base) / (integer_white - base));
      }
}

struct photograph
{
  pinned_source source;
  decoded_image decoded;
  edit image;

  explicit photograph (const std::filesystem::path &path)
      : source (pinned_source::read (path).value ()),
        decoded (decode_source (source)), image (*initial_edit (decoded))
  {
  }

  settings &
  method ()
  {
    for (auto &item : image.stack)
      if (item.params.is<demosaic_settings> ())
        return item.params;
    std::abort ();
  }
  void
  use (reconstruction by)
  {
    cases::set (method (), &demosaic_settings::method, by);
  }

  request_ptr
  request (std::optional<pixel_rect> region = {}) const
  {
    revision_resources available;
    available.originals.emplace (source.id (), source);
    return capture_request (
        cases::valid (image), available,
        { region.value_or (photo_bounds (image, decoded)) });
  }
};

// one edit gives the same pixels in one piece, in tiles, on the device and
// after it is reopened
static image_buffer
_consistent (const photograph &photo, backend device, float eps,
             std::optional<pixel_rect> region = {})
{
  _check (*decode_edit (encode_edit (cases::valid (photo.image)))
          == photo.image);
  auto reopened = photo;
  reopened.image = *decode_edit (encode_edit (cases::valid (photo.image)));
  const memory_budget budget (std::size_t (1) << 30);
  const auto request = photo.request (region);
  tile_stats tiled;
  const auto r = request->options.region;
  const auto reference = region
                             ? evaluate_tiled (request, photo.decoded, budget,
                                               { r.width, r.height })
                                   .pixels
                             : evaluate_photo (request, photo.decoded).pixels;
  for (const int size : { 29, 67 })
    {
      const auto parts
          = evaluate_tiled (reopened.request (region), reopened.decoded,
                            budget, { size, size - 2, false, &tiled, device });
      _same (parts.pixels, reference, eps);
      _check (!tiled.whole_frame && tiled.tiles > 1 && !tiled.retry_code);
      _check (tiled.device_tiles
              == (device == backend::cpu ? 0 : tiled.tiles));
    }
  return reference;
}

// EXIF 2.32, tag 0x0112: which stored sample appears at a displayed position
static std::array<int, 2>
_stored (int orientation, int x, int y, int width, int height)
{
  const int right = width - 1, bottom = height - 1;
  switch (orientation)
    {
    case 2:
      return { right - x, y };
    case 3:
      return { right - x, bottom - y };
    case 4:
      return { x, bottom - y };
    case 5:
      return { y, x };
    case 6:
      return { y, bottom - x };
    case 7:
      return { right - y, bottom - x };
    case 8:
      return { right - y, x };
    default:
      return { x, y };
    }
}

static void
_monochrome (const std::filesystem::path &path, backend device)
{
  using namespace cases;
  constexpr int width = sensor_width - 1 - sensor_left,
                height = sensor_height - 1 - sensor_top;
  for (const auto &[bits, floating] :
       { std::pair{ 16, false }, { 16, true }, { 32, true } })
    for (int orientation = 1; orientation <= 8; ++orientation)
      {
        write_sensor (path,
                      { input_kind::monochrome, bits, floating, orientation });
        photograph photo (path);
        const auto &f = photo.decoded.facts;
        _check (f.kind () == input_kind::monochrome && f.mosaic ()
                && f.backend == raw_backend::tiff);
        _check (photo.decoded.integer_mosaic () == !floating
                && f.white == (floating ? 1.f : integer_white));
        _check (f.black == _absolute (floating ? float_black : integer_black));

        // no filters to balance, and exposure defaults without the color
        // offset (iop/exposure.c:358-362)
        _check (photo.image.input.kind == input_kind::monochrome
                && photo.image.stack.size () == 3);
        _check (photo.method ().as<demosaic_settings> ().method
                == reconstruction::monochrome);
        const auto &e
            = photo.image.stack.back ().params.as<exposure_settings> ();
        _check (e.ev == 0 && e.black == 0);
        const auto pixels = _consistent (photo, device, .00001f);
        const bool turned = orientation >= 5;
        _check (pixels.bounds ()
                == pixel_rect{ 0, 0, turned ? height : width,
                               turned ? width : height });
        for (int y = 0; y < pixels.bounds ().height; ++y)
          for (int x = 0; x < pixels.bounds ().width; ++x)
            {
              const auto [sx, sy] = _stored (orientation, x, y, width, height);
              for (int c = 0; c < 3; ++c)
                _close (pixels (x, y, c),
                        sensor_signal (sx + sensor_left, sy + sensor_top));
              _check (pixels (x, y, 3) == 1);
            }
      }

  photograph photo (path);
  auto invalid = photo.image;
  invalid.stack.front ().params = rawprepare_settings{ unbalanced };
  _check (validate_order (invalid).error ().what
          == edit_problem::missing_fact);
  photo.use (reconstruction::vng4);
  _check (validate_order (photo.image).error ().what
          == edit_problem::missing_fact);
}

static void
_floating (const std::filesystem::path &path, backend device)
{
  using namespace cases;
  // values above the white level and between integer codes survive
  const auto signal = [] (int x, int y)
    {
      return sensor_signal (x, y) * (x % 7 == 0 ? 8 : 1)
             + (y % 5 == 0 ? 0x1p-20f : 0);
    };
  write_sensor (path, { input_kind::bayer, 32, true }, signal);
  photograph photo (path);
  _check (photo.decoded.facts.kind () == input_kind::bayer
          && !photo.decoded.integer_mosaic ());
  const auto raw = cases::normalized (photo.decoded);
  const auto r = raw.bounds ();
  _check (r
          == pixel_rect{ sensor_left, sensor_top,
                         sensor_width - 1 - sensor_left,
                         sensor_height - 1 - sensor_top });
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      _close (raw (x, y), signal (x, y), 0x1p-22);
  _consistent (photo, device, .002f);

  // automatic exposure measures the samples as it does integer codes
  const auto h = analyze_raw (photo.decoded);
  _check (std::reduce (h.counts.begin (), h.counts.end ())
          == std::uint32_t (r.width) * r.height);
  // an even light at a quarter of the range, whatever the type of the samples
  constexpr float level = .25f;
  for (const bool floating : { false, true })
    {
      write_sensor (path, { input_kind::bayer, floating ? 32 : 16, floating },
                    [&] (int, int) { return level; });
      photograph automatic (path);
      const auto &f = automatic.decoded.facts;
      const auto [low, high] = std::ranges::minmax (f.black);
      const float black = std::reduce (f.black.begin (), f.black.end ()) / 4,
                  top = high + level * (f.white - high);
      _check (low < high);
      _close (deflicker_ev (analyze_raw (automatic.decoded), 100, -3),
              -3 - std::log2 ((top - black) / (f.white - black)), .001);
      exposure_settings e{ .deflicker = true, .percentile = 25, .target = -3 };
      for (auto &item : automatic.image.stack)
        if (item.params.is<exposure_settings> ())
          item.params = e;
      _check (camera_exposure (f).sensor);
      _consistent (automatic, device, .002f);
    }

  write_sensor (path, { input_kind::monochrome });
  _check (
      analyze_raw (decode_source (pinned_source::read (path).value ())).black
      == 160);

  // only the camera libraries read 24-bit floats
  for (const auto kind : { input_kind::bayer, input_kind::monochrome })
    {
      write_sensor (path, { kind, 24, true, 6 });
      if (!DT_TEST_RAWSPEED && !DT_TEST_LIBRAW)
        {
          _rejects ([&] { photograph{ path }; });
          continue;
        }
      photograph packed (path);
      const auto &f = packed.decoded.facts;
      // LibRaw moves an odd Bayer origin to the next even site
      const bool even = !DT_TEST_RAWSPEED && kind == input_kind::bayer;
      const auto active
          = even ? pixel_rect{ 4, 2, r.width - 1, r.height - 1 } : r;
      _check (f.kind () == kind && f.backend != raw_backend::tiff
              && !packed.decoded.integer_mosaic ());
      _check (f.white == 1 && f.black == _absolute (float_black)
              && f.exif_orientation == 6 && f.active == active);
      const auto plane = cases::normalized (packed.decoded);
      for (int y = active.y; y < active.y + active.height; ++y)
        for (int x = active.x; x < active.x + active.width; ++x)
          _close (plane (x, y), sensor_signal (x, y));
      if (kind == input_kind::bayer)
        _check (f.cfa == photo.decoded.facts.cfa
                && f.xyz_to_camera == photo.decoded.facts.xyz_to_camera);
    }
}

static void
_four_color (const std::filesystem::path &path, backend device)
{
  using namespace cases;
  write_sensor (path, { input_kind::four_color });
  photograph photo (path);
  const auto &f = photo.decoded.facts;
  _check (f.kind () == input_kind::four_color
          && photo.image.input.kind == input_kind::four_color);
  // G M / Y C starts at (3,1), so the absolute cell begins with cyan
  _check (f.cfa.sites == std::array<std::uint8_t, 4>{ 2, 3, 1, 0 });
  _check (f.fourth && f.fourth->neutral == .625f);
  for (int i = 0; i < 3; ++i)
    _close (f.fourth->xyz[i], four_matrix[9 + i]);
  // the response to D65 makes the colors equal, whatever the as-shot neutral
  const auto gains = sensor_gains (
      photo.image.stack[0].params.as<rawprepare_settings> (), f);
  constexpr float d65[]{ .950428f, 1, 1.088900f };
  std::array<float, 4> daylight{};
  for (int c = 0; c < 4; ++c)
    for (int j = 0; j < 3; ++j)
      daylight[c] += four_matrix[3 * c + j] * d65[j];
  for (int c = 0; c < 4; ++c)
    _close (gains[c], daylight[1] / daylight[c], .0001);
  auto &highlights = cases::step<ops::highlights_settings> (photo.image);
  _check (highlights.enabled
          && highlights.params.as<ops::highlights_settings> ().mode
                 == ops::highlight_method::clip);
  highlights.enabled = false;
  // the numbers below belong to the gains of the as-shot neutral
  constexpr std::array<float, 4> scene{ 2, 1, 4 / 3.f, 1.6f };
  photo.image.stack[0].params = rawprepare_settings{ scene };
  photo.image.stack.pop_back ();
  const auto balanced
      = on_sensor (rawprepare_settings{ scene }, sensor_codes (photo.decoded),
                   photo.decoded, device);
  for (int y = 20; y < 22; ++y)
    for (int x = 20; x < 22; ++x)
      _close (balanced (x, y), sensor_signal (x, y) * scene[f.cfa.at (x, y)]);
  _check (!valid_operation (rawprepare_settings{ { { 2, 1, 1, 0 } } }));

  photo.image.working = DT_COLORSPACE_LIN_REC709;
  // from a separate evaluation of iop/demosaicing/vng.c:20-335 followed by the
  // pseudoinverse of common/colorspaces.c:2495-2645, relative to the active
  // origin
  photo.image.stack.back ().enabled = false;
  _check (photo.method ().as<demosaic_settings> ().method
          == reconstruction::vng4);
  const auto pixels = _consistent (photo, device, .0002f);
  constexpr struct
  {
    int x, y;
    float rgb[3];
  } expected[]{ { 20, 20, { .569665f, 1.449249f, .048943f } },
                { 21, 20, { -3.100969f, 1.090676f, 1.012280f } },
                { 20, 21, { -2.510264f, 1.429806f, .795385f } },
                { 21, 21, { -2.839541f, 1.615825f, 1.089530f } },
                { 50, 41, { 3.368852f, 1.288291f, -.156294f } } };
  for (const auto &site : expected)
    for (int c = 0; c < 3; ++c)
      _close (pixels (site.x - sensor_left, site.y - sensor_top, c),
              site.rgb[c], .002);

  // every filter reaches the picture. the fourth is not an opacity
  photo.use (reconstruction::photosites);
  const auto sites = _consistent (photo, device, .00001f);
  // columns of the pseudoinverse
  constexpr float columns[4][3]{ { -1.71971f, .68266f, .16827f },
                                 { 2.36181f, -.56274f, .85546f },
                                 { -2.72231f, .19653f, 1.17515f },
                                 { 3.08022f, .68356f, -1.19888f } };
  for (int y = 20; y < 22; ++y)
    for (int x = 20; x < 22; ++x)
      for (int c = 0; c < 3; ++c)
        _close (sites (x - sensor_left, y - sensor_top, c),
                balanced (x, y) * columns[f.cfa.at (x, y)][c], .002);
  photo.use (reconstruction::monochrome);
  const auto gray = _consistent (photo, device, .00001f);
  for (int c = 0; c < 3; ++c)
    _close (gray (17, 19, c), balanced (20, 20));

  for (auto method : { reconstruction::rcd, reconstruction::ppg,
                       reconstruction::markesteijn })
    {
      photo.use (method);
      _check (validate_order (photo.image).error ().what
              == edit_problem::missing_fact);
    }
  photo.method ()
      = demosaic_settings{ .method = reconstruction::vng4, .sharpen = true };
  _check (validate_order (photo.image).error ().what
          == edit_problem::missing_fact);
  photo.method () = demosaic_settings{ .method = reconstruction::vng4 };

  // a uniform patch returns its own linear Rec. 709 color, scaled by the green
  // response to white
  constexpr float color[]{ .3f, .2f, .1f };
  constexpr float xyz[3][3]{ { .4124564f, .3575761f, .1804375f },
                             { .2126729f, .7151522f, .0721750f },
                             { .0193339f, .1191920f, .9503041f } };
  std::array<float, 4> response{}, white{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 3; ++k)
        {
          response[i] += four_matrix[3 * i + j] * xyz[j][k] * color[k];
          white[i] += four_matrix[3 * i + j] * xyz[j][k];
        }
  write_sensor (path, { input_kind::four_color, 32, true }, [&] (int x, int y)
                  { return std::max (0.f, response[f.cfa.at (x, y)]); });
  for (const auto working :
       { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 })
    {
      photograph patch (path);
      patch.image.working = working;
      patch.image.stack.pop_back ();
      patch.image.stack.back ().enabled = false;
      const auto result = _consistent (patch, device, .00001f);
      // ITU-R BT.2087, linear BT.709 to BT.2020
      constexpr float wide[3][3]{ { .6274f, .3293f, .0433f },
                                  { .0691f, .9195f, .0114f },
                                  { .0164f, .0880f, .8956f } };
      for (int c = 0; c < 3; ++c)
        {
          const float target = working == DT_COLORSPACE_LIN_REC709
                                   ? color[c]
                                   : wide[c][0] * color[0]
                                         + wide[c][1] * color[1]
                                         + wide[c][2] * color[2];
          _close (result (40, 40, c), target * white[1], .0005);
          _close (result (0, 0, c), target * white[1], .0005);
        }
      // the as-shot neutral is the camera's response to its illuminant
      auto neutral = patch.decoded.facts;
      neutral.as_shot_neutral = { white[0], white[1], white[2] };
      neutral.fourth->neutral = white[3];
      operation_context context{};
      context.frame.facts = &neutral;
      context.working = working;
      context.sensor_gains = sensor_gains ({}, neutral);
      const auto scene = camera_illuminant (context).value ();
      _close (scene[0], d65[0], .001);
      _close (scene[2], d65[2], .001);
      revision_resources available;
      available.originals.emplace (patch.source.id (), patch.source);
      render_options options{ photo_bounds (patch.image, patch.decoded) };
      options.detail = true;
      const auto flat = evaluate_photo (
          capture_request (cases::valid (patch.image), available, options),
          patch.decoded);
      _check (flat.detail.has_value ());
      _close ((*flat.detail) (40, 40), 0);
    }

  // a calibration change cannot reuse earlier pixels
  auto changed = photo.decoded;
  changed.facts.fourth->xyz[1] += .1f;
  const auto request = photo.request ();
  _check (make_cache_key (*request, photo.decoded, cache_stage::working)
          != make_cache_key (*request, changed, cache_stage::working));

  write_sensor (path, { .kind = input_kind::four_color, .neutral = false });
  _rejects ([&] { photograph{ path }; });
  write_sensor (path, { .kind = input_kind::four_color, .matrix = false });
  _rejects ([&] { photograph{ path }; });
}

static pixel_rect
_center (pixel_rect frame)
{
  return { frame.width / 2 - 75, frame.height / 2 - 65, 151, 131 };
}

static void
_camera (const std::filesystem::path &dir, backend device)
{
  for (const auto *name : { "bayer4.crw", "mire1-xtrans.raf", "xtransIV.raf" })
    {
      std::fprintf (stderr, "%s\n", name);
      if (!DT_TEST_RAWSPEED && !DT_TEST_LIBRAW)
        {
          _rejects ([&] { photograph{ dir / name }; });
          continue;
        }
      photograph photo (dir / name);
      const auto &f = photo.decoded.facts;
      _check (
          f.backend
          == (DT_TEST_RAWSPEED ? raw_backend::rawspeed : raw_backend::libraw));
      if (std::string_view (name).ends_with ("crw"))
        {
          _check (f.kind () == input_kind::four_color
                  && f.model == "PowerShot G1");
          // rawspeed/data/cameras.xml:2112-2117 and
          // LibRaw/src/tables/colordata.cpp:284-285
          constexpr std::array<float, 12> libraw{ -.5686f, 1.03f,   .2223f,
                                                  .4725f,  -.1157f, .4383f,
                                                  -.6128f, 1.0783f, .6163f,
                                                  -.2688f, 1.2093f, .0604f };
          const auto &expected
              = DT_TEST_RAWSPEED ? cases::four_matrix : libraw;
          for (int i = 0; i < 12; ++i)
            _close (i < 9 ? (*f.xyz_to_camera)[i] : f.fourth->xyz[i - 9],
                    expected[i]);
          _check (f.fourth->neutral > 0
                  && photo.method ().as<demosaic_settings> ().method
                         == reconstruction::vng4);
        }
      else
        _check (f.kind () == input_kind::xtrans && !f.fuji_rotation_pos
                && photo.method ().as<demosaic_settings> ().method
                       == reconstruction::markesteijn);
      const auto pixels
          = _consistent (photo, device, .002f,
                         _center (photo_bounds (photo.image, photo.decoded)));
      const auto r = pixels.bounds ();
      for (int y = r.y; y < r.y + r.height; ++y)
        for (int x = r.x; x < r.x + r.width; ++x)
          for (int c = 0; c < 3; ++c)
            _check (std::isfinite (pixels (x, y, c)));
    }
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const std::string_view name = argc > 1 ? argv[1] : "cpu";
  const auto device = name == "vulkan"   ? backend::vulkan
                      : name == "opencl" ? backend::opencl
                                         : backend::cpu;
  if (argc > 2)
    {
      _camera (argv[2], device);
      return 0;
    }
  const auto path = paths.home / "sensor.dng";
  if (DT_TEST_RAWSPEED)
    for (bool masked : { false, true })
      _site_levels (path, masked);
  _monochrome (path, device);
  _floating (path, device);
  _four_color (path, device);
}
