/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// how the colors of an original enter an edit. all that is expected here
// follows from the definition of D65, the primaries and the camera matrix

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/photo.h"
#include "runtime/point.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;
using triple = std::array<double, 3>;

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (!value)
    {
      std::fprintf (stderr, "failed line %u\n", at.line ());
      std::abort ();
    }
}

static void
_close (double actual, double expected, double eps = 2e-5,
        std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected)
        <= eps * std::max (1., std::abs (expected))))
    {
      std::fprintf (stderr, "%.7g and not %.7g\n", actual, expected);
      _check (false, at);
    }
}

static bool
_rejects (auto run)
{
  try
    {
      run ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

// CIE 1931 chromaticities
static triple
_light (double x, double y)
{
  return { x / y, 1, (1 - x - y) / y };
}
static const triple d65 = _light (.31271, .32902);
static const triple lights[]{ d65, _light (.44757, .40745), // A
                              _light (.34567, .35850),      // D50
                              _light (.37208, .37529),      // FL2
                              _light (.27, .28),
                              // blue lamps, beyond what can be set by hand
                              _light (.18, .12), _light (.17, .08) };

// XYZ to the sensor of a real camera, in the way of DNG
static const std::array<float, 9> camera{ .8139f,  -.2171f, -.0664f,
                                          -.8747f, 1.6541f, .2295f,
                                          -.1295f, .2008f,  .8093f };

static triple
_response (const triple &xyz)
{
  triple out{};
  for (int i = 0; i < 9; ++i)
    out[i / 3] += camera[i] * xyz[i % 3];
  return out;
}

// an even patch of these camera responses
static pinned_source
_taken (const std::filesystem::path &path, const triple &patch)
{
  constexpr bayer_pattern cfa{ { 0, 1, 1, 2 } };
  cases::write_sensor (
      path, { input_kind::bayer, 32, true },
      [&] (int x, int y)
        {
          return float (
              patch[cfa.at (x - cases::sensor_left, y - cases::sensor_top)]);
        });
  return pinned_source::read (path).value ();
}

static decoded_image
_recorded (decoded_image image, const triple &light, bool matrix, bool neutral)
{
  const auto white = _response (light);
  auto &f = image.facts;
  f.xyz_to_camera = matrix ? std::optional{ camera } : std::nullopt;
  f.as_shot_neutral.reset ();
  if (neutral)
    f.as_shot_neutral
        = { float (white[0] / white[1]), 1, float (white[2] / white[1]) };
  return image;
}

struct photograph
{
  pinned_source source;
  decoded_image decoded;
  edit image;

  photograph (const std::filesystem::path &path, const triple &light,
              const triple &patch, bool matrix = true, bool neutral = true)
      : source (_taken (path, patch)),
        decoded (_recorded (decode_source (source), light, matrix, neutral)),
        image (*initial_edit (decoded))
  {
    for (auto &item : image.stack)
      if (item.params.is<exposure_settings> ()
          || item.params.is<ops::highlights_settings> ())
        item.enabled = false;
  }

  image_buffer
  render (std::map<asset_id, pinned_asset> assets = {}) const
  {
    revision_resources available{ {}, std::move (assets), {} };
    available.originals.emplace (source.id (), source);
    return evaluate_photo (capture_request (cases::valid (image), available,
                                            { photo_bounds (image, decoded) }),
                           decoded)
        .pixels;
  }
};

constexpr dt_colorspaces_color_profile_type_t spaces[]{
  DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
  DT_COLORSPACE_PROPHOTO_RGB
};

static void
_sensor (const std::filesystem::path &path)
{
  // the gains make D65 neutral. neither the light nor the scene changes them
  const auto white = _response (d65);
  for (const auto &light : lights)
    {
      const photograph photo (path, light, { .1, .2, .3 });
      const auto gains = sensor_gains ({}, photo.decoded.facts);
      for (int c = 0; c < 3; ++c)
        _close (gains[c], white[1] / white[c]);
      _check (gains[1] == 1);
      _check (photo.image.input
              == input_traits{ input_kind::bayer, sensor_color::as_shot });
    }

  // a gray surface stays gray under each light, in proportion to what it
  // reflects, and far above the white level as well
  for (const auto &light : lights)
    for (const auto working : spaces)
      {
        const auto seen = _response (light);
        double unit = 0;
        for (const double reflected : { .18, 1., 6. })
          {
            photograph photo (path, light,
                              { reflected * seen[0] / seen[1], reflected,
                                reflected * seen[2] / seen[1] });
            photo.image.working = working;
            const auto pixels = photo.render ();
            const auto gray = pixels (30, 30, 1);
            if (!unit)
              unit = gray / reflected;
            _check (unit > .5 && unit < 2);
            for (int c = 0; c < 3; ++c)
              _close (pixels (30, 30, c), unit * reflected, 5e-5);
          }
      }

  // a color under D65 comes back as itself
  constexpr double rec709[3][3]{ { .4123908, .3575843, .1804808 },
                                 { .2126390, .7151687, .0721923 },
                                 { .0193308, .1191948, .9505322 } };
  const triple color{ .3, .2, .1 };
  triple xyz{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      xyz[i] += rec709[i][j] * color[j];
  photograph patch (path, d65, _response (xyz));
  patch.image.working = DT_COLORSPACE_LIN_REC709;
  const auto pixels = patch.render ();
  for (int c = 0; c < 3; ++c)
    _close (pixels (30, 30, c), color[c] * white[1], 1e-4);

  // the working space is a choice of numbers and not of colors
  photograph tungsten (path, lights[1], { .5, .4, .2 });
  const auto xyz_in = [&] (dt_colorspaces_color_profile_type_t working)
    {
      tungsten.image.working = working;
      const auto rgb = tungsten.render ();
      const auto &m = working_profile (working).to_xyz;
      triple out{};
      for (int i = 0; i < 9; ++i)
        out[i % 3] += m[i] * rgb (30, 30, i / 3);
      return out;
    };
  const auto reference = xyz_in (spaces[0]);
  for (const auto working : spaces)
    {
      const auto same = xyz_in (working);
      for (int c = 0; c < 3; ++c)
        _close (same[c], reference[c]);
    }
}

// what a file does not record is neither invented nor an error of the render
static void
_unknown (const std::filesystem::path &path)
{
  const triple patch{ .25, .5, .4 };
  for (const bool matrix : { false, true })
    for (const bool neutral : { false, true })
      {
        photograph photo (path, lights[1], patch, matrix, neutral);
        const bool recorded = matrix && neutral;
        const auto expected = !matrix    ? sensor_color::unknown
                              : !neutral ? sensor_color::calibrated
                                         : sensor_color::as_shot;
        _check (photo.image.input.color == expected);
        _check (photo.image.stack.size () == (recorded ? 5 : 4));
        const auto pixels = photo.render ();
        if (!matrix)
          {
            _check (photo.image.color.profile == DT_COLORSPACE_LIN_REC709);
            auto prior = photo;
            prior.image.color = {};
            prior.image
                = *decode_edit (encode_edit (cases::valid (prior.image)));
            for (const auto space : spaces)
              {
                auto converted = photo;
                converted.image.working = space;
                const auto rgb = converted.render ();
                const auto legacy = prior.render ();
                for (int c = 0; c < 3; ++c)
                  {
                    const auto expected_channel = [&] (int k)
                      {
                        return patch[k]
                               / (neutral ? (*photo.decoded.facts
                                                  .as_shot_neutral)[k]
                                          : 1);
                      };
                    _close (legacy (30, 30, c), expected_channel (c));
                    double xyz = 0, expected_xyz = 0;
                    for (int k = 0; k < 3; ++k)
                      {
                        xyz += working_profile (space).to_xyz[k * 3 + c]
                               * rgb (30, 30, k);
                        expected_xyz
                            += working_profile (DT_COLORSPACE_LIN_REC709)
                                   .to_xyz[k * 3 + c]
                               * expected_channel (k);
                      }
                    _close (xyz, expected_xyz);
                  }
              }
          }

        // adding the operation by hand works on any of them
        const instance added{ instance_id{ 9 },
                              channelmixerrgb_settings{
                                  scene_illuminant::custom } };
        auto by_hand = photo;
        by_hand.image = *present (insert_default (photo.image, added));
        const auto same = by_hand.render ();
        for (int c = 0; c < 3; ++c)
          _close (same (30, 30, c), pixels (30, 30, c));
        auto asked = photo.image;
        asked.stack.push_back (
            { instance_id{ 9 },
              channelmixerrgb_settings{ scene_illuminant::as_shot } });
        _check (validate_order (asked).has_value () == recorded);

        // an edit that remembers more than the file has is not its edit
        asked.input.color = sensor_color::as_shot;
        photo.image = asked;
        _check (validate_order (asked).has_value ()
                && _rejects ([&] { photo.render (); }) == !recorded);
      }
}

// a camera can record a white that no light has, for example without its
// infrared filter. sensor gains that do not fit the file do the same
static void
_impossible (const std::filesystem::path &path)
{
  photograph photo (path, lights[1], { .25, .5, .4 });
  const auto unadapted = [&]
    {
      auto without = photo;
      without.image.stack.pop_back ();
      return without.render ();
    };
  const auto changes = [&]
    {
      const auto shown = photo.render (), plain = unadapted ();
      double most = 0;
      for (int c = 0; c < 3; ++c)
        most = std::max<double> (
            most, std::abs (shown (30, 30, c) - plain (30, 30, c)));
      return most > 0;
    };
  _check (photo.image.stack.back ().params.is<channelmixerrgb_settings> ());
  _check (changes ());
  photo.image.stack.front ().params
      = rawprepare_settings{ std::array{ 1.f, 1.f, .01f, 1.f } };
  _check (!changes ());
  photo.image.stack.front ().params = rawprepare_settings{};
  for (const auto neutral : { std::array{ .5f, 1.f, .01f },
                              { 1e-6f, 1.f, 1e-6f },
                              { 1.f, 1.f, 100.f } })
    {
      photo.decoded.facts.as_shot_neutral = neutral;
      _check (!changes ());
    }
}

static void
_assigned (const std::filesystem::path &path)
{
  // balanced samples are the numbers of the assigned space
  photograph photo (path, d65, { .25, .5, .4 });
  photo.image.stack.pop_back ();
  photo.image.working = DT_COLORSPACE_LIN_REC2020;
  const auto gains = sensor_gains ({}, photo.decoded.facts);
  const auto wide = linear_icc (DT_COLORSPACE_LIN_REC2020);
  for (const bool file : { false, true })
    {
      photo.image.color = file ? input_color{ DT_COLORSPACE_FILE, wide.id () }
                               : input_color{ DT_COLORSPACE_LIN_REC2020 };
      std::map<asset_id, pinned_asset> assets{ { wide.id (), wide } };
      const auto pixels = photo.render (assets);
      const triple patch{ .25, .5, .4 };
      for (int c = 0; c < 3; ++c)
        _close (pixels (30, 30, c), patch[c] * gains[c], 1e-4);
    }
  _check (!linear_primaries (builtin_icc (DT_COLORSPACE_SRGB)));

  // the samples of a picture mean what the edit says
  cases::write_chart (path);
  const auto source = pinned_source::read (path).value ();
  edit image = *initial_edit (decode_source (source));
  image.working = DT_COLORSPACE_LIN_REC2020;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  available.assets.emplace (wide.id (), wide);
  for (const auto &color : { input_color{ DT_COLORSPACE_LIN_REC2020 },
                             input_color{ DT_COLORSPACE_FILE, wide.id () } })
    {
      image.color = color;
      const auto decoded = decode_original (image, available);
      const auto request = capture_request (cases::valid (image), available,
                                            { photo_bounds (image, decoded) });
      const auto pixels = evaluate_photo (request, decoded).pixels;
      const auto r = pixels.bounds ();
      for (int y = 0; y < r.height; ++y)
        for (int x = 0; x < r.width; ++x)
          for (int c = 0; c < 4; ++c)
            _check (pixels (x, y, c) == cases::chart[y * r.width + x][c]);
      _check (_rejects (
          [&] { evaluate_photo (request, decode_source (source)); }));
    }
}

static void
_gamut ()
{
  constexpr pixel_rect r{ 0, 0, 16, 16 };
  auto rgb
      = image_buffer::allocate (r, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x)
      for (int c = 0; c < 4; ++c)
        rgb (x, y, c)
            = c == 3 ? .25f : 3 * std::sin (1.f * x + 2 * c) + .1f * y;
  const auto limited = [&] (const image_buffer &in, color_gamut gamut,
                            dt_colorspaces_color_profile_type_t working)
    {
      return on_host ([&] (device_chain &chain)
                        { return clip_gamut (chain, in, gamut, working); });
    };
  for (const auto working : spaces)
    for (const auto gamut : { color_gamut::unlimited, color_gamut::rec709,
                              color_gamut::adobe_rgb, color_gamut::rec2020 })
      {
        const auto once = limited (rgb, gamut, working);
        const auto twice = limited (once, gamut, working);
        for (int y = 0; y < 16; ++y)
          for (int x = 0; x < 16; ++x)
            {
              triple in{}, out{};
              if (gamut != color_gamut::unlimited)
                for (int i = 0; i < 9; ++i)
                  {
                    const auto to
                        = [&] (const image_buffer &image, triple &sum)
                      {
                        double xyz = 0;
                        for (int j = 0; j < 3; ++j)
                          xyz += working_profile (working)
                                     .to_xyz[3 * j + i / 3]
                                 * image (x, y, j);
                        sum[i % 3] += gamut_profile (gamut).from_xyz[i] * xyz;
                      };
                    to (rgb, in);
                    to (once, out);
                  }
              const bool inside = std::ranges::min (in) >= 0;
              for (int c = 0; c < 3; ++c)
                {
                  // light stays, however bright, and only what is outside
                  // moves
                  if (inside)
                    _check (once (x, y, c) == rgb (x, y, c));
                  if (std::abs (in[c]) > 1e-5)
                    _close (out[c], std::max (in[c], 0.), 1e-4);
                  _close (twice (x, y, c), once (x, y, c), 1e-4);
                }
              _check (once (x, y, 3) == .25f);
            }
      }
}

int
main ()
{
  const cases::profile paths;
  _sensor (paths.output / "sensor.dng");
  _unknown (paths.output / "sensor.dng");
  _impossible (paths.output / "sensor.dng");
  _assigned (paths.output / "sensor.dng");
  _gamut ();
}
