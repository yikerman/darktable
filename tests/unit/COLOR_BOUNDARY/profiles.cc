/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// the profile that an edit gives to a sensor: tables of an ICC profile, and
// those of a DNG or a DCP file. the expected colors are those of LittleCMS in
// double precision, and of the DNG specification as camera.h computes it

#include "codecs/dng_profile.h"
#include "codecs/input.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/camera_profile.h"
#include "runtime/photo.h"
#include "runtime/point.h"
#include "tests/unit/COLOR_BOUNDARY/camera.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/profile.h"

#include <cstring>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

static backend device = backend::cpu;

// an even picture of one sensor color, as fractions of the sensor's range
struct photograph
{
  pinned_source source;
  revision_resources available{};
  decoded_image decoded;
  edit image;

  photograph (const fs::path &path, const triple &patch, const dng_tags &tags,
              const triple &neutral)
      : source (taken (path, patch, tags, neutral)),
        decoded (decode_source (source)), image (*initial_edit (decoded))
  {
    available.originals.emplace (source.id (), source);
    image.working = DT_COLORSPACE_LIN_REC2020;
    cases::step<exposure_settings> (image).enabled = false;
    cases::step<ops::highlights_settings> (image).enabled = false;
  }

  static pinned_source
  taken (const fs::path &path, const triple &patch, const dng_tags &tags,
         const triple &neutral)
  {
    constexpr bayer_pattern cfa{ { 0, 1, 1, 2 } };
    write_sensor (
        path, { input_kind::bayer, 32, true }, [&] (int x, int y)
          { return float (patch[cfa.at (x - sensor_left, y - sensor_top)]); },
        [&] (TIFF *t) { write_dng_profile (t, tags, neutral); });
    return pinned_source::read (path).value ();
  }

  void
  assign (const pinned_asset &profile)
  {
    check_input_profile (profile, decoded.facts);
    available.assets.emplace (profile.id (), profile);
    image.color = { DT_COLORSPACE_FILE, profile.id () };
  }

  // without the adaptation to the light of the scene
  photograph
  lit () const
  {
    auto result = *this;
    std::erase_if (result.image.stack, [] (const instance &item)
                     { return item.params.is<channelmixerrgb_settings> (); });
    return result;
  }

  triple
  rgb () const
  {
    auto photo
        = prepare_photo (capture_request (valid (image), available,
                                          { photo_bounds (image, decoded) }),
                         decoded);
    photo.plan.device = device;
    const auto result = evaluate_photo (photo);
    check (result.stats.target == device && !result.stats.retry_code);
    const auto &pixels = result.pixels.pixels;
    check (pixels (30, 30, 3) == 1);
    return { pixels (30, 30, 0), pixels (30, 30, 1), pixels (30, 30, 2) };
  }

  // relative to a white of D50
  triple
  xyz () const
  {
    const auto &m = working_profile (image.working).to_xyz;
    const auto v = rgb ();
    triple out{};
    for (int i = 0; i < 9; ++i)
      out[i % 3] += m[i] * v[i / 3];
    return out;
  }
};

static void
_same (const triple &actual, const triple &expected, double eps = 2e-4,
       std::source_location at = std::source_location::current ())
{
  for (int i = 0; i < 3; ++i)
    close (actual[i], expected[i], eps, at);
}

static triple
_scaled (triple v, double k)
{
  for (auto &x : v)
    x *= k;
  return v;
}

// colors in the light of the scene, relative to its white. all of them give a
// positive signal
static const triple surfaces[]{
  { .3, .2, .1 }, { .16, .25, .2 }, { .2, .2, .2 }, { .06, .05, .2 }
};

static triple
_under (const dng_model &model, const triple &surface, double k = 1)
{
  return { k * surface[0] * model.white[0], k * surface[1],
           k * surface[2] * model.white[2] };
}

// neutral light of the sensor's green g has the luminance g in each profile,
// so that a choice between them does not change the exposure
static triple
_rendered (const dng_model &model, const triple &sensor)
{
  return times (scaling (_scaled ({ 1, 1, 1 }, model.seen (model.white)[1])),
                times (model.to_pcs (), sensor));
}

static void
_calibration (const fs::path &path)
{
  const dng_tags tags;
  const auto expect = [&] (const dng_tags &t, const matrix &individual)
    {
      const photograph photo (path, { .1, .2, .3 }, t, { .5, 1, .7 });
      // the first matrix is that of a lamp. the second is for daylight
      const auto wanted = times (individual, t.color_d65);
      for (int i = 0; i < 9; ++i)
        close ((*photo.decoded.facts.xyz_to_camera)[i], wanted[i], 1e-5);
    };
  expect (tags, times (scaling (tags.balance), tags.calibration_d65));
  // a calibration for another model of the camera says nothing here
  auto other = tags;
  other.signature = "someone";
  expect (other, scaling (tags.balance));
}

// DNG 1.7.1 p. 36 permits either representation of the as-shot white
static void
_white_xy (const fs::path &path)
{
  dng_tags tags;
  const auto model = model_of (tags, false, true);
  const auto neutral = model.seen (model.white);
  const auto sensor = model.seen (_under (model, surfaces[0]));
  photograph by_neutral (path, sensor, tags, neutral);
  tags.white_xy = { .4599f, .4106f };
  photograph by_xy (path, sensor, tags, {});
  check (by_xy.image.input.color == sensor_color::as_shot);
  auto old = by_xy.lit ();
  old.image.input.color = sensor_color::calibrated;
  check (matches (old.image, by_xy.decoded));
  auto missing = by_xy.decoded;
  missing.facts.as_shot_neutral.reset ();
  check (!matches (by_xy.image, missing));
  by_xy.image.color.profile = by_neutral.image.color.profile
      = DT_COLORSPACE_DNG_LOOK;
  _same (by_xy.xyz (), by_neutral.xyz ());
  _same (by_xy.xyz (), _rendered (model, sensor));
}

static void
_specification (const fs::path &path)
{
  for (const bool daylight : { false, true })
    for (const int variant : { 0, 1, 2 })
      {
        dng_tags tags;
        if (variant == 1)
          tags.forward_a = tags.forward_d65 = {};
        if (variant == 2)
          tags.signature = "someone";
        const auto model = model_of (tags, daylight, variant != 2);
        const auto neutral = _scaled (model.seen (model.white),
                                      1 / model.seen (model.white)[1]);
        for (const auto &surface : surfaces)
          for (const double k : { 1., 9. })
            {
              const auto sensor = model.seen (_under (model, surface, k));
              photograph photo (path, sensor, tags, neutral);
              const auto expected = _rendered (model, sensor);
              photo.image.color.profile = DT_COLORSPACE_DNG_LOOK;
              for (const auto working :
                   { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
                     DT_COLORSPACE_PROPHOTO_RGB })
                {
                  photo.image.working = working;
                  _same (photo.xyz (), expected);
                }
              // the same profile as a file, in both byte orders
              for (const bool little : { false, true })
                {
                  photo.assign (pinned_asset (dcp_file (tags, little)));
                  _same (photo.xyz (), expected);
                }
            }
        // before the adaptation, a gray surface has the light of the scene
        photograph gray (path, _scaled (neutral, .4), tags, neutral);
        gray.image.color.profile = DT_COLORSPACE_DNG_LOOK;
        const auto shown = gray.lit ().xyz ();
        constexpr matrix bradford{ .8951, .2664, -.1614, -.7502, 1.7135,
                                   .0367, .0389, -.0685, 1.0296 };
        const auto a = times (bradford, d50), b = times (bradford, d65);
        const auto seen = times (
            times (inverted (bradford),
                   times (scaling ({ b[0] / a[0], b[1] / a[1], b[2] / a[2] }),
                          bradford)),
            shown);
        close (seen[0] / seen[1], model.white[0], 1e-3);
        close (seen[2] / seen[1], model.white[2], 1e-3);
      }
}

// a light between the two of the profile: its neutral follows from the mixed
// matrices, and the application has to find both from the neutral alone
static void
_mixed (const fs::path &path)
{
  const dng_tags tags;
  const double x = .3457, y = .3585;
  const double n = (x - .3320) / (.1858 - y),
               t = 449 * n * n * n + 3525 * n * n + 6823.3 * n + 5520.33;
  const double weight = (1 / t - 1 / 6500.) / (1 / 2850. - 1 / 6500.);
  check (weight > .1 && weight < .9);
  const auto mix = [&] (matrix a, matrix b)
    {
      for (int i = 0; i < 9; ++i)
        a[i] = weight * a[i] + (1 - weight) * b[i];
      return a;
    };
  // color matrices are first scaled to a largest response of one to D50
  const auto even = [] (const matrix &m)
    {
      const auto most = std::ranges::max (times (m, d50));
      return times (scaling ({ 1 / most, 1 / most, 1 / most }), m);
    };
  for (const bool forward : { true, false })
    {
      auto own = tags;
      if (!forward)
        own.forward_a = own.forward_d65 = {};
      const dng_model model{
        mix (even (tags.color_a), even (tags.color_d65)),
        times (scaling (tags.balance),
               mix (tags.calibration_a, tags.calibration_d65)),
        forward ? std::optional{ mix (*tags.forward_a, *tags.forward_d65) }
                : std::nullopt,
        light (x, y)
      };
      const auto neutral = model.seen (model.white);
      for (const auto &surface : surfaces)
        {
          const auto sensor = model.seen (_under (model, surface));
          photograph photo (path, sensor, own,
                            _scaled (neutral, 1 / neutral[1]));
          photo.image.color.profile = DT_COLORSPACE_DNG_LOOK;
          _same (photo.xyz (), _rendered (model, sensor));
        }
    }
}

static hue_sat
_map (int values, bool encoded)
{
  hue_sat map{ 6, 4, values, encoded, {} };
  for (int v = 0; v < values; ++v)
    for (int h = 0; h < map.hues; ++h)
      for (int s = 0; s < map.saturations; ++s)
        map.entries.insert (
            map.entries.end (),
            { float (s ? 8 * std::sin (h + v) : 0),
              float (1 + .15 * std::cos (2 * h + s)),
              float (s ? 1 + .1 * std::sin (h + 2 * s + v) : 1) });
  return map;
}

static triple
_mapped (const dng_model &model, const hue_sat &map, const triple &sensor)
{
  const auto white = model.seen (model.white);
  const double level = std::ranges::max (white) / white[1];
  const auto &p = working_profile (DT_COLORSPACE_PROPHOTO_RGB);
  matrix to, from;
  for (int i = 0; i < 9; ++i)
    {
      to[i % 3 * 3 + i / 3] = p.from_xyz[i];
      from[i % 3 * 3 + i / 3] = p.to_xyz[i];
    }
  const auto rgb = times (to, _scaled (_rendered (model, sensor), level));
  // above white, light keeps its color
  const auto bright = std::max (1., std::ranges::max (rgb));
  return times (from, _scaled (hue_sat_mapped (map, _scaled (rgb, 1 / bright)),
                               bright / level));
}

static void
_look (const fs::path &path)
{
  for (const bool daylight : { false, true })
    for (const int values : { 1, 3 })
      for (const bool encoded : { false, true })
        {
          dng_tags tags;
          tags.map = _map (values, encoded);
          const auto model = model_of (tags, daylight);
          const auto white = model.seen (model.white);
          const auto neutral = _scaled (white, 1 / white[1]);
          for (const auto &surface : surfaces)
            for (const double k : { .3, 1., 4., 40. })
              {
                const auto sensor = model.seen (_under (model, surface, k));
                photograph photo (path, sensor, tags, neutral);
                photo.image.color.profile = DT_COLORSPACE_DNG_LOOK;
                _same (photo.xyz (), _mapped (model, *tags.map, sensor), 4e-4);
              }
          // neutral light stays neutral, however bright
          for (const double k : { .2, 1., 2., 1000. })
            {
              photograph photo (path, _scaled (neutral, k), tags, neutral);
              photo.image.color.profile = DT_COLORSPACE_DNG_LOOK;
              const auto rgb = photo.rgb ();
              _same (rgb, { k, k, k }, 4e-4);
            }
        }

  // a map that changes nothing changes nothing, also outside of its space
  dng_tags plain, same;
  same.map = _map (3, true);
  for (std::size_t i = 0; i < same.map->entries.size (); ++i)
    same.map->entries[i] = i % 3 != 0;
  const auto model = model_of (plain, true);
  const auto white = model.seen (model.white);
  for (const auto &patch : { triple{ .9, .01, .01 },
                             { .01, .9, .01 },
                             { .01, .01, .9 },
                             { 3, .1, 0 },
                             { -.01, .002, -.01 },
                             { -.1, -.2, -.1 },
                             { .5, -.2, .5 } })
    {
      triple found[2];
      for (const bool map : { false, true })
        {
          photograph photo (path, patch, map ? same : plain,
                            _scaled (white, 1 / white[1]));
          photo.image.color.profile = DT_COLORSPACE_DNG_LOOK;
          found[map] = photo.rgb ();
        }
      _same (found[1], found[0]);
    }

  // the same for the map alone, down to no light at all
  const auto &entries = same.map->entries;
  camera_profile alone ({}, { DT_COLORSPACE_LIN_REC709 }, {},
                        DT_COLORSPACE_LIN_REC709, { 1, 1, 1, 1 });
  constexpr camera_profile::linear unit{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  auto table = std::make_shared<Halide::Runtime::Buffer<float>> (3, 4, 6, 3);
  std::ranges::copy (entries, table->data ());
  constexpr std::array<rgba, 8> colors{ { { 0, -.1f, -.2f, .5f },
                                          { 1e-7f, -.3f, 0, 1 },
                                          { 1e-5f, -.3f, .2f, 1 },
                                          { -.1f, -.1f, -.4f, 0 },
                                          { 0, 0, 0, .25f },
                                          { 4, -4, 0, 1 },
                                          { .2f, .2f, .2f, 1 },
                                          { 1, 0, 1, 1 } } };
  auto image = image_buffer::allocate (
      { 0, 0, 8, 1 }, { color_model::rgb, channel_role::alpha });
  for (int x = 0; x < 8; ++x)
    std::ranges::copy (colors[x], &image (x, 0, 0));
  for (const bool encoded : { false, true })
    {
      alone.colors = camera_profile::look{ unit, unit, table, encoded };
      const auto seen
          = run_device (device, memory_budget (SIZE_MAX), {},
                        [&] (device_chain &chain)
                          { return apply_profile (chain, image, alone); })
                .pixels;
      for (int x = 0; x < 8; ++x)
        for (int c = 0; c < 4; ++c)
          close (seen (x, 0, c), colors[x][c], 1e-5);
    }
}

static pinned_asset
_saved (cmsHPROFILE profile)
{
  cmsUInt32Number size = 0;
  check (cmsSaveProfileToMem (profile, nullptr, &size));
  std::vector<std::uint8_t> bytes (size);
  check (cmsSaveProfileToMem (profile, bytes.data (), &size));
  cmsCloseProfile (profile);
  return pinned_asset (bytes);
}

// what profiling software makes for a camera: a table to Lab
static pinned_asset
_table_profile ()
{
  auto *p = cmsCreateProfilePlaceholder (nullptr);
  cmsSetProfileVersion (p, 2.4);
  cmsSetDeviceClass (p, cmsSigInputClass);
  cmsSetColorSpace (p, cmsSigRgbData);
  cmsSetPCS (p, cmsSigLabData);
  cmsWriteTag (p, cmsSigMediaWhitePointTag, cmsD50_XYZ ());
  auto *lut = cmsPipelineAlloc (nullptr, 3, 3);
  auto *grid = cmsStageAllocCLut16bit (nullptr, 17, 3, 3, nullptr);
  cmsStageSampleCLut16bit (
      grid,
      [] (const cmsUInt16Number *in, cmsUInt16Number *out, void *) -> int
        {
          const double r = in[0] / 65535., g = in[1] / 65535.,
                       b = in[2] / 65535.;
          const cmsCIEXYZ xyz{ .9642 * (.6 * r + .3 * g + .1 * b),
                               .3 * r + .65 * g + .05 * b,
                               .8249 * (.05 * g + .95 * b) };
          cmsCIELab lab;
          cmsXYZ2Lab (cmsD50_XYZ (), &lab, &xyz);
          lab.a *= 1.1;
          cmsFloat2LabEncodedV2 (out, &lab);
          return 1;
        },
      nullptr, 0);
  cmsPipelineInsertStage (lut, cmsAT_END, grid);
  check (cmsWriteTag (p, cmsSigAToB0Tag, lut));
  cmsPipelineFree (lut);
  return _saved (p);
}

static pinned_asset
_curve_profile ()
{
  std::array<cmsUInt16Number, 33> values;
  for (int i = 0; i < 33; ++i)
    values[i] = cmsUInt16Number (65535 * std::pow (i / 32., 1.2) + .5);
  auto *curve = cmsBuildTabulatedToneCurve16 (nullptr, 33, values.data ());
  cmsToneCurve *curves[]{ curve, curve, curve };
  constexpr cmsCIExyY white{ .3457, .3585, 1 };
  constexpr cmsCIExyYTRIPLE primaries{ { .7, .3, 1 },
                                       { .2, .75, 1 },
                                       { .13, .04, 1 } };
  auto *p = cmsCreateRGBProfile (&white, &primaries, curves);
  cmsFreeToneCurve (curve);
  return _saved (p);
}

static void
_tables (const fs::path &path)
{
  const dng_tags tags;
  const auto model = model_of (tags, true);
  const auto white = model.seen (model.white);
  const auto neutral = _scaled (white, 1 / white[1]);
  for (const auto &profile : { _table_profile (), _curve_profile () })
    {
      check (!linear_primaries (profile));
      const auto bytes = profile.bytes ();
      auto *from = cmsOpenProfileFromMem (bytes.data (), bytes.size ()),
           *to = cmsCreateXYZProfile ();
      auto *transform = cmsCreateTransform (
          from, TYPE_RGB_DBL, to, TYPE_XYZ_DBL, INTENT_RELATIVE_COLORIMETRIC,
          cmsFLAGS_NOOPTIMIZE);
      check (transform);
      const auto expected = [&] (triple rgb)
        {
          const auto bright = std::max (1., std::ranges::max (rgb));
          rgb = _scaled (rgb, 1 / bright);
          triple out;
          cmsDoTransform (transform, rgb.data (), out.data (), 1);
          return _scaled (out, bright);
        };
      for (const auto &balanced : { triple{ .2, .3, .4 },
                                    { .9, .2, .1 },
                                    { 1, 1, 1 },
                                    { .5, .5, .5 },
                                    { 2, 1, .5 },
                                    { 7, 7, 7 },
                                    { .1, 30, 4 } })
        {
          triple sensor;
          for (int c = 0; c < 3; ++c)
            sensor[c] = balanced[c] * neutral[c];
          photograph photo (path, sensor, tags, neutral);
          const auto gains = sensor_gains ({}, photo.decoded.facts);
          for (int c = 0; c < 3; ++c)
            close (gains[c] * neutral[c], 1, 1e-4);
          photo.assign (profile);
          _same (photo.lit ().xyz (), expected (balanced), 1e-3);
        }
      // the brightest part of a gray scale stays gray and keeps its steps
      triple last{};
      for (const double k : { .5, .9, 1., 1.1, 2., 50. })
        {
          photograph photo (path, _scaled (neutral, k), tags, neutral);
          photo.assign (profile);
          const auto rgb = photo.lit ().rgb ();
          for (int c = 0; c < 3; ++c)
            check (rgb[c] > last[c]);
          last = rgb;
        }
      cmsDeleteTransform (transform);
      cmsCloseProfile (from);
      cmsCloseProfile (to);
    }

  // the neutral of the camera is white after the adaptation
  const auto lamp = model_of (tags, false);
  const auto seen
      = _scaled (lamp.seen (lamp.white), 1 / lamp.seen (lamp.white)[1]);
  photograph photo (path, seen, tags, seen);
  photo.assign (_table_profile ());
  const auto rgb = photo.rgb ();
  close (rgb[0], rgb[1], 1e-3);
  close (rgb[2], rgb[1], 1e-3);
}

static void
_refused (const fs::path &path)
{
  const dng_tags tags;
  const photograph photo (path, { .1, .2, .3 }, tags, { .5, 1, .7 });
  const auto &sensor = photo.decoded.facts;
  const auto dcp = dcp_file (tags);
  check_input_profile (pinned_asset (dcp), sensor);
  check (read_dcp (dcp).name == "a look");

  // a part of a file is refused or read, and nothing else
  for (std::size_t n = 0; n < dcp.size (); ++n)
    try
      {
        read_dcp ({ dcp.data (), n });
      }
    catch (const std::invalid_argument &)
      {
      }
  auto empty = dcp;
  empty[8] = 0;
  check (refuses ([&] { read_dcp (empty); }));
  check (refuses ([&] { read_dcp ({}); }));

  const pinned_asset ink = press (true),
                     broken (std::vector<std::uint8_t> (200)),
                     srgb = builtin_icc (DT_COLORSPACE_SRGB);
  check (refuses ([&] { check_input_profile (ink, sensor); }));
  check (refuses ([&] { check_input_profile (broken, sensor); }));
  write_chart (path);
  auto picture = decode_source (*pinned_source::read (path)).facts;
  check_input_profile (srgb, picture);
  check (refuses ([&] { check_input_profile (ink, picture); }));
  check (refuses ([&] { check_input_profile (pinned_asset (dcp), picture); }));
  picture.samples = color_model::cmyk;
  check_input_profile (ink, picture);
  check (refuses ([&] { check_input_profile (srgb, picture); }));
  picture.samples = color_model::lab;
  check (refuses ([&] { check_input_profile (srgb, picture); }));

  // sensors that no profile fits
  for (const auto kind : { input_kind::four_color, input_kind::monochrome })
    {
      write_sensor (path, { kind });
      const auto original = decode_source (*pinned_source::read (path));
      check (refuses ([&] { check_input_profile (srgb, original.facts); }));
      for (const auto &color : { input_color{ DT_COLORSPACE_FILE, srgb.id () },
                                 input_color{ DT_COLORSPACE_DNG_LOOK } })
        {
          auto image = *initial_edit (original);
          image.color = color;
          check (!validate_order (image));
        }
    }
  // a DNG without a profile cannot be shown with it
  write_sensor (path, { input_kind::bayer });
  const auto original = decode_source (*pinned_source::read (path));
  check (!original.facts.dng || !original.facts.dng->profile);
  auto image = *initial_edit (original);
  image.color.profile = DT_COLORSPACE_DNG_LOOK;
  check (validate_order (image).has_value () && !matches (image, original));
}

int
main (int argc, char **argv)
{
  if (argc > 1)
    device = std::string_view (argv[1]) == "vulkan" ? backend::vulkan
                                                    : backend::opencl;
  const profile paths;
  const auto file = paths.output / "sensor.dng";
  _white_xy (file);
  _calibration (file);
  _specification (file);
  _mixed (file);
  _look (file);
  _tables (file);
  _refused (file);
}
