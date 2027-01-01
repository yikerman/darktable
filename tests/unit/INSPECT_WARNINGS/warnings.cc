/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/borders/settings.h"
#include "runtime/delivery.h"
#include "runtime/dispatch.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/cases.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/render.h"

#include <cmath>

using namespace dt;
using cases::check;
using cases::rgba;

namespace
{
constexpr auto wide = DT_COLORSPACE_LIN_REC2020;
constexpr sample_format rgb{ color_model::rgb, channel_role::alpha };
constexpr rgba bright{ 1, 0, 0, .375f }, dark{ 0, 0, 1, .375f },
    saturated{ 0, 1, 1, .375f }, neutral{ .5f, .5f, .5f, .375f };

bound_target
_target (dt_colorspaces_color_profile_type_t type, float peak = 203)
{
  return bind_target ({ type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 1, peak });
}

rgba
_at (const image_buffer &pixels, int x, int y)
{
  return { pixels (x, y, 0), pixels (x, y, 1), pixels (x, y, 2),
           pixels (x, y, 3) };
}

image_buffer
_gray (pixel_rect area)
{
  auto pixels = image_buffer::allocate (area, rgb);
  for (int y = area.y; y < area.y + area.height; ++y)
    for (int x = area.x; x < area.x + area.width; ++x)
      for (int c = 0; c < 4; ++c)
        pixels (x, y, c) = neutral[c];
  return pixels;
}

struct scene
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 1 } };
  revision_resources available{};
  edit image{};
  render_options options{};

  explicit scene (pixel_rect area)
  {
    available.originals.emplace (source.id (), source);
    image.source = source.id ();
    image.working = wide;
    options.region = area;
    options.display = display_targets{ _target (wide) };
    options.gamut.emplace ();
    options.scope = true;
  }

  request_ptr
  request (const bound_target &delivery) const
  {
    return capture_request (cases::valid (image), available, options,
                            delivery);
  }
};

// sRGB window codes to Rec.2020 light (ITU-R BT.2087)
void
_managed (rgba mark, rgba window)
{
  const auto decode = [] (float v)
    { return v <= .04045 ? v / 12.92 : std::pow ((v + .055) / 1.055, 2.4); };
  const double r = decode (window[0]), g = decode (window[1]),
               b = decode (window[2]);
  cases::close (mark[0], .6274 * r + .3293 * g + .0433 * b, .0002);
  cases::close (mark[1], .0691 * r + .9195 * g + .0114 * b, .0002);
  cases::close (mark[2], .0164 * r + .0880 * g + .8956 * b, .0002);
  check (mark[3] == window[3]);
}

void
_patches ()
{
  // Rec.2020 patches and fits from 568e41788a
  // src/tests/unittests/iop/test_colorout.c:38-54
  constexpr std::array<rgba, 12> patches{ { { 0, 0, 0 },
                                            { .18f, .18f, .18f },
                                            { .999f, .999f, .999f },
                                            { 1.05f, 1.05f, 1.05f },
                                            { 4.8f, 4.8f, 4.8f },
                                            { 5.1f, 5.1f, 5.1f },
                                            { 50, 50, 50 },
                                            { 0, .4f, 0 },
                                            { .3f, .25f, .2f },
                                            { .2f, .3f, -.05f },
                                            { -.02f, -.02f, -.02f },
                                            neutral } };
  const pixel_rect area{ 7, 9, 4, 3 };
  auto pixels = _gray (area);
  for (int i = 0; i < 12; ++i)
    for (int c = 0; c < 3; ++c)
      pixels (area.x + i % 4, area.y + i / 4, c) = patches[i][c];
  scene s (area);
  for (const auto &[profile, flags] :
       { std::pair{ DT_COLORSPACE_SRGB, "d..bbbbs.sd." },
         std::pair{ DT_COLORSPACE_PQ_REC2020, "d.....b..sd." },
         std::pair{ DT_COLORSPACE_HLG_REC2020, "d....bb..sd." } })
    {
      const auto delivery = _target (profile, 1000);
      s.options.gamut = gamut_warning{ .upper = 100 };
      const auto marked = make_frame (*s.request (delivery), { pixels, {} });
      s.options.display->tones = window_encoding::srgb;
      const auto managed = make_frame (*s.request (delivery), { pixels, {} });
      s.options.display->tones = window_encoding::monitor;
      s.options.gamut.reset ();
      const auto clean = make_frame (*s.request (delivery), { pixels, {} });
      check (!clean.warnings && marked.warnings && managed.warnings
             && clean.scope && marked.scope && managed.scope);
      check (marked.scope->target == delivery);
      for (int i = 0; i < 12; ++i)
        {
          const int x = area.x + i % 4, y = area.y + i / 4;
          const auto photo = _at (clean.pixels, x, y);
          check (photo == _at (marked.pixels, x, y));
          check (_at (marked.scope->codes, x, y)
                 == _at (clean.scope->codes, x, y));
          const auto expected = flags[i] == 'b'   ? bright
                                : flags[i] == 's' ? saturated
                                : flags[i] == 'd' ? dark
                                                  : photo;
          check (_at (*marked.warnings, x, y) == expected);
          check (_at (managed.pixels, x, y) == photo
                 && _at (managed.scope->codes, x, y)
                        == _at (clean.scope->codes, x, y));
          const auto shown = _at (*managed.warnings, x, y);
          if (flags[i] == '.')
            check (shown == photo);
          else
            _managed (shown, expected);
        }
      if (profile != DT_COLORSPACE_SRGB)
        cases::close (marked.scope->codes (7, 10),
                      profile == DT_COLORSPACE_PQ_REC2020 ? .74900036
                                                          : .99604026,
                      .00004);
    }
}

void
_thresholds ()
{
  scene s ({ 0, 0, 6, 1 });
  auto pixels = _gray (s.options.region);
  constexpr std::array gray{ 0.f, .03125f, .03126f, .5f, .5001f, 1.f };
  for (int x = 0; x < 6; ++x)
    for (int c = 0; c < 3; ++c)
      pixels (x, 0, c) = gray[x];
  const auto frame = [&]
    {
      return make_frame (*s.request (_target (DT_COLORSPACE_SRGB_TRC_REC2020)),
                         { pixels, {} });
    };
  s.options.gamut = gamut_warning{ 1, -5, 50 };
  auto f = frame ();
  check (_at (*f.warnings, 1, 0) == dark && _at (*f.warnings, 4, 0) == bright);
  check (_at (*f.warnings, 2, 0) == _at (f.pixels, 2, 0)
         && _at (*f.warnings, 3, 0) == neutral);
  s.options.gamut->upper = 0;
  f = frame ();
  check (_at (*f.warnings, 0, 0) == dark && _at (*f.warnings, 1, 0) == bright);
  s.options.gamut = gamut_warning{ 0 };
  f = frame ();
  check (_at (*f.warnings, 0, 0) == rgba{ 1, 1, 1, .375f }
         && _at (*f.warnings, 5, 0) == rgba{ 0, 0, 0, .375f });
  pixels (2, 0, 1) = -.01f;
  s.options.gamut = gamut_warning{ 2 };
  f = frame ();
  // 568e41788a src/develop/pixelpipe_hb.c:2433
  constexpr rgba pastel{ .934f, .7f, .371f, .375f };
  check (_at (*f.warnings, 2, 0) == pastel);
  s.options.display->tones = window_encoding::srgb;
  f = frame ();
  _managed (_at (*f.warnings, 0, 0), { .512f, .934f, .371f, .375f });
  _managed (_at (*f.warnings, 2, 0), pastel);
  _managed (_at (*f.warnings, 5, 0), { .371f, .434f, .934f, .375f });
  const auto icc = bind_target ({ DT_COLORSPACE_FILE, "brg.icc",
                                  DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
                                builtin_icc (DT_COLORSPACE_BRG));
  s.options.display = display_targets{ icc };
  f = frame ();
  check (_at (*f.warnings, 2, 0) == pastel);
  check (f.monitor_codes
         && _at (*f.warnings, 3, 0) == _at (*f.monitor_codes, 3, 0));
  s.options.display->tones = window_encoding::srgb;
  f = frame ();
  for (int c = 0; c < 3; ++c)
    cases::close ((*f.warnings) (2, 0, c), pastel[(c + 2) % 3], .0002);
  check ((*f.warnings) (2, 0, 3) == pastel[3]);
  s.options.gamut->upper = 101;
  check (cases::refuses (frame));
  s.options.gamut.reset ();
  s.options.raw = raw_warning{ .threshold = -1 };
  check (cases::refuses (frame));
  s.options.display.reset ();
  s.options.purpose = render_purpose::export_file;
  s.options.raw.emplace ();
  check (cases::refuses (frame));
}

void
_proof ()
{
  scene s ({ 0, 0, 4, 1 });
  auto pixels = _gray (s.options.region);
  for (int c = 0; c < 3; ++c)
    {
      pixels (0, 0, c) = 1.5f;
      pixels (1, 0, c) = 2.1f;
      pixels (2, 0, c) = c == 1 ? .4f : 0.f;
      pixels (3, 0, c) = 0;
    }
  const auto frame = [&] (const bound_target &delivery)
    { return make_frame (*s.request (delivery), { pixels, {} }); };
  const auto linear = _target (wide);
  check (!frame (linear).warnings);
  const auto file = bind_target ({ DT_COLORSPACE_FILE, "matrix.icc",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
                                 builtin_icc (DT_COLORSPACE_SRGB));
  const auto matrix = frame (file);
  check (_at (*matrix.warnings, 2, 0) == saturated);
  const auto light = scope_primaries (*matrix.scope);
  cases::close (light (0, 0), 1, 1e-4);
  s.options.display->proof = bind_proof (
      { DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC, 1, 406 });
  const auto seen = frame (linear);
  cases::close (seen.scope->codes (0, 0), 1.5, 1e-5);
  cases::close (seen.scope->codes (1, 0), 2, 1e-5);
  check (_at (*seen.warnings, 0, 0) == _at (seen.pixels, 0, 0));
  check (_at (*seen.warnings, 1, 0) == bright
         && _at (*seen.warnings, 2, 0) == saturated);
  check (_at (*seen.warnings, 3, 0) == dark);
  const auto sdr = frame (_target (DT_COLORSPACE_SRGB));
  check (_at (*sdr.warnings, 0, 0) == bright);
  cases::close (sdr.scope->codes (0, 0), 1, 1e-5);
  const auto press = bind_proof ({ DT_COLORSPACE_FILE, "test.icc",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 },
                                 cases::press (true));
  s.options.display->proof = press;
  const auto proof = frame (linear);
  s.options.display->paper = true;
  const auto paper = frame (linear);
  check (_at (*paper.warnings, 3, 0) == dark
         && _at (*paper.warnings, 0, 0) == bright);
  check (_at (proof.pixels, 2, 0) != _at (paper.pixels, 2, 0));
  check (_at (proof.scope->codes, 2, 0) == _at (paper.scope->codes, 2, 0));
  const auto printed = frame (press);
  check (printed.scope->target.settings.type == DT_COLORSPACE_SRGB);
  check (_at (*printed.warnings, 0, 0) == bright);
  check (printed.scope->codes (0, 0, 3) == .375f);
  const auto black = pick_device (*printed.scope, { 3, 0, 1, 1 });
  check (black && black->mean[3] > .9f);
  check (!pick_device (*seen.scope, { 0, 0, 1, 1 }));
  const auto area = pick_device (*printed.scope, { 2, 0, 2, 1 });
  const auto point = pick_device (*printed.scope, { 2, 0, 1, 1 });
  check (area && point && area->channels == 4);
  const auto &codes = *printed.scope->device;
  for (int c = 0; c < 4; ++c)
    {
      const float a = codes (2, 0, c) / 65535.f, b = codes (3, 0, c) / 65535.f;
      cases::close (point->mean[c], a, 1e-6);
      cases::close (area->mean[c], (a + b) * .5f, 1e-6);
      cases::close (area->minimum[c], std::min (a, b), 1e-6);
      cases::close (area->maximum[c], std::max (a, b), 1e-6);
    }
}

void
_borders ()
{
  scene s ({ 0, 0, 8, 8 });
  s.image.stack.push_back (
      { instance_id{ 1 }, ops::borders_settings{ .size = .5f } });
  const auto target = _target (DT_COLORSPACE_SRGB_TRC_REC2020);
  auto pixels = _gray ({ 0, 0, 4, 4 });
  pixels (0, 0, 1) = -.5f;
  const auto original = cases::rgb_original (s.source.id (), pixels, wide);
  render_dispatch engine ({ .edge = 2 });
  render_stats stats;
  const auto frame = [&]
    {
      const auto request = s.request (target);
      const auto result = engine.render (request, original, {}, &stats);
      return make_frame (*request, result);
    };
  const auto export_codes = [&]
    {
      render_options file{ s.options.region };
      file.purpose = render_purpose::export_file;
      file.depth = precision::u8;
      const auto request = capture_request (cases::valid (s.image),
                                            s.available, file, target);
      return std::get<sample_buffer<std::uint8_t>> (
          deliver_pixels (*request, engine.render (request, original)).pixels);
    };
  const auto before = export_codes ();
  auto f = frame ();
  check (stats.tiles.tiles == 16 && _at (*f.warnings, 2, 2) == saturated);
  check (_at (*f.warnings, 0, 0) == _at (f.pixels, 0, 0));
  s.options.gamut->colorscheme = 0;
  f = frame ();
  check (stats.reused && _at (*f.warnings, 2, 2) == neutral);
  s.options.display->tones = window_encoding::srgb;
  f = frame ();
  check (stats.reused);
  _managed (_at (*f.warnings, 2, 2), neutral);
  s.options.display->tones = window_encoding::monitor;
  f = frame ();
  check (stats.reused && _at (*f.warnings, 2, 2) == neutral);
  s.options.gamut->upper = 25;
  f = frame ();
  check (!stats.reused && _at (*f.warnings, 2, 2) == rgba{ 0, 0, 0, .375f });
  s.options.gamut.reset ();
  check (!frame ().warnings && !stats.reused);
  s.options.gamut.emplace ();
  s.options.raw.emplace ();
  s.options.display->proof = _target (DT_COLORSPACE_SRGB);
  check (frame ().warnings.has_value ());
  const auto after = export_codes ();
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x)
      for (int c = 0; c < 4; ++c)
        check (before (x, y, c) == after (x, y, c));
}

void
_sensor ()
{
  scene s ({ 0, 0, 3, 41 });
  input_facts facts{};
  facts.decoder = image_decoder::bayer;
  facts.full = { 0, 0, 43, 5 };
  facts.active = { 1, 1, 41, 3 };
  facts.exif_orientation = 6;
  facts.cfa = { { 0, 1, 1, 2 } };
  auto raw = sample_buffer<std::uint16_t>::allocate (
      facts.full, { color_model::none, channel_role::sensor });
  for (int y = 0; y < 5; ++y)
    for (int x = 0; x < 43; ++x)
      raw (x, y) = 0;
  // after EXIF rotation (x,y) maps to (3-y,x-1)
  raw (40, 2) = 1023;
  raw (41, 3) = 543;
  raw (41, 2) = 542;
  decoded_image source{ s.source.id (), facts, raw };
  s.image = *initial_edit (source);
  cases::set (s.image.stack.front ().params, &rawprepare_settings::levels,
              ops::raw_levels{ { 61, 63, 65, 67 }, 1023 });
  const auto pixels = _gray (s.options.region);
  s.options.gamut.reset ();
  s.options.raw.emplace ();
  const auto frame = [&]
    {
      return make_frame (*s.request (_target (wide)), { pixels, {} }, &source);
    };
  auto f = frame ();
  check (_at (*f.warnings, 1, 39) == bright);
  check (_at (*f.warnings, 0, 40) == _at (f.pixels, 0, 40));
  s.options.raw->threshold = .5f;
  f = frame ();
  check (_at (*f.warnings, 0, 40) == dark);
  check (_at (*f.warnings, 1, 40) == _at (f.pixels, 1, 40));
  s.options.raw = raw_warning{ 1, 3, .5f };
  f = frame ();
  check (_at (*f.warnings, 0, 40) == rgba{ 0, 0, 0, .375f });
  s.options.raw->mode = 2;
  f = frame ();
  check ((*f.warnings) (0, 40, 2) == 0
         && (*f.warnings) (0, 40, 0) == f.pixels (0, 40, 0));
  check (_at (f.scope->codes, 0, 40) == _at (f.scope->codes, 1, 40));
  s.options.display->tones = window_encoding::srgb;
  check (_at (*frame ().warnings, 0, 40) == rgba{ .5f, .5f, 0, .375f });
  s.options.raw = raw_warning{ 1, 1, .5f };
  f = frame ();
  _managed (_at (*f.warnings, 0, 40), { 0, 1, 0, .375f });
  check (_at (*f.warnings, 1, 40) == neutral);
  s.options.raw->mode = 0;
  f = frame ();
  _managed (_at (*f.warnings, 1, 39), bright);
  _managed (_at (*f.warnings, 0, 40), dark);
  s.options.display->tones = window_encoding::monitor;
  source.facts.decoder = image_decoder::xtrans;
  source.facts.xtrans = cases::fuji;
  source.facts.white = 1023;
  s.image = *initial_edit (source);
  s.options.raw.emplace ();
  f = frame ();
  check (_at (*f.warnings, 1, 39) == dark);
}
}

int
main ()
{
  _patches ();
  _thresholds ();
  _proof ();
  _borders ();
  _sensor ();
}
