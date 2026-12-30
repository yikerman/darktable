/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/negadoctor/pick.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <source_location>
#include <stdexcept>

using namespace dt;
using namespace dt::ops;
using film = negadoctor_settings;

static void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("failure at line "
                              + std::to_string (where.line ()));
}

static double
_print (const film &p, int c, double input)
{
  const double base = p.stock == film_stock::color ? p.base[c] : p.base[0];
  const double bias
      = std::pow (10., double (p.offset) * p.shadows[c] * p.illuminant[c]);
  const double t = std::pow (std::max (input, 0x1p-32) / base,
                             double (p.illuminant[c]) / p.dmax);
  const double dark = std::max (0., 1. + p.black - bias * t);
  const double print = std::pow (dark * std::exp2 (double (p.ev)), p.gamma);
  const double span = 1. - p.soft_clip;
  if (print <= p.soft_clip || span == 0)
    return std::min (print, 1.);
  return p.soft_clip - span * std::expm1 ((p.soft_clip - print) / span);
}

static void
_wedge (film p, backend target)
{
  constexpr std::array levels{ 1e9f,     2.f,      1.f,   .8f,     .4f,
                               .1f,      .01f,     .001f, .00001f, 0x1p-24f,
                               0x1p-32f, 0x1p-36f, 0.f,   -2.f };
  auto input
      = image_buffer::allocate ({ -3, 4, int (levels.size ()), 1 },
                                { color_model::rgb, channel_role::alpha });
  for (int i = 0; i < int (levels.size ()); ++i)
    {
      for (int c = 0; c < 3; ++c)
        input (i - 3, 4, c) = film{}.base[c] * levels[i];
      input (i - 3, 4, 3) = (i + 1) * .0625f;
    }
  edit image{};
  image.stack = { { instance_id{ 8 }, p } };
  const auto restored = decode_edit (encode_edit (cases::valid (image)));
  _check (*restored == image);
  const auto result = cases::apply (restored->stack.front ().params, input,
                                    target, memory_budget{ 4096 });
  _check (result.stats.target == target);
  for (int i = 0; i < int (levels.size ()); ++i)
    {
      const int x = i - 3;
      _check (input (x, 4, 3) == result.pixels (x, 4, 3));
      for (int c = 0; c < 3; ++c)
        {
          const auto y = result.pixels (x, 4, c);
          _check (y >= 0 && y <= 1
                  && std::abs (y - _print (p, c, input (x, 4, c))) < 4e-6);
          if (i)
            _check (y >= result.pixels (x - 1, 4, c));
        }
    }
}

static void
_picks ()
{
  const film p{ .base = { 1, 1, 1 }, .dmax = 2, .offset = 0, .black = 0 };
  const picker_values sample{ { .1f, .01f, .1f },
                              { .001f, .0001f, .001f },
                              { .5f, .8f, 1 } };
  const auto pick
      = [&] (film_pick target) { return sample_film (p, target, sample); };
  _check (pick (film_pick::base).base == sample.mean);
  _check (std::abs (pick (film_pick::dmax).dmax - 4) < 1e-6f);
  _check (pick (film_pick::offset).offset == 0);
  _check (std::abs (pick (film_pick::black).black - .1f) < 1e-6f);
  _check (std::abs (std::exp2 (pick (film_pick::exposure).ev) - .96 / .99)
          < 1e-6);
  const auto low = pick (film_pick::shadows).shadows,
             high = pick (film_pick::illuminant).illuminant;
  for (int c = 0; c < 3; ++c)
    {
      _check (std::abs (low[c] - (c == 1 ? .5 : 1)) < 1e-6);
      _check (std::abs (high[c] - (c == 1 ? 1 : 2)) < 1e-6);
    }
  const picker_values clear{ p.base, p.base, p.base };
  for (auto target :
       { film_pick::shadows, film_pick::illuminant, film_pick::exposure })
    _check (sample_film (p, target, clear) == p);
  auto negative = p;
  negative.black = -.25f;
  negative.ev = 0;
  _check (sample_film (negative, film_pick::exposure, clear) == negative);
  for (int c = 0; c < 3; ++c)
    {
      auto mixed = sample;
      mixed.minimum[c] = mixed.mean[c] = mixed.maximum[c] = 1;
      _check (sample_film (negative, film_pick::exposure, mixed) == negative);
      _check (sample_film (p, film_pick::exposure, mixed) == p);
    }
  const picker_values dark{};
  _check (sample_film (p, film_pick::dmax, dark).dmax == 6);
  _check (sample_film (p, film_pick::dmax, clear).dmax == .1f);
  _check (sample_film (p, film_pick::offset, dark).offset == 1);
  _check (sample_film (p, film_pick::black, dark).black == -.5f);
  _check (sample_film (p, film_pick::base, { { -1, 0, 2 }, {}, {} }).base
          == film::rgb{ 1e-5f, 1e-5f, 1.5f });
  _check (sample_film (p, film_pick::illuminant,
                       { { .1f, .00001f, .01f }, {}, {} })
              .illuminant[0]
          == 2);
  _check (
      sample_film (p, film_pick::exposure, { {}, { .81f, .81f, .81f }, {} }).ev
      == 1);
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto &spec = operation (film::name);
  _check (spec.instances == instance_policy::single
          && spec.presets.size () == 2);
  _check (defaults (film::name).as<film> () == film{});
  _check (preset (film::name, spec.presets[0]).as<film> ()
          == film{ .base = { 1.13f, .49f, .27f }, .dmax = 1.6f });
  _check (preset (film::name, spec.presets[1]).as<film> ()
          == film{ .stock = film_stock::monochrome,
                   .base = { 1, 1, 1 },
                   .dmax = 2.2f,
                   .gamma = 5,
                   .ev = 0 });
  _check (!valid_operation (film{ .base = { 0, 1, 1 } }));
  _check (!valid_operation (film{ .dmax = 9.63296f }));
  _wedge ({}, target);
  for (const auto &choice : spec.presets)
    _wedge (preset (film::name, choice).as<film> (), target);
  for (auto stock : { film_stock::color, film_stock::monochrome })
    {
      _wedge ({ .stock = stock,
                .shadows = { .45f, 1.2f, 1.4f },
                .illuminant = { 1.2f, .75f, 1.5f },
                .offset = -.25f,
                .black = .1f,
                .gamma = 2,
                .soft_clip = .5f,
                .ev = .25f },
              target);
      _wedge ({ .stock = stock,
                .dmax = .1f,
                .offset = 1,
                .black = .5f,
                .gamma = 8,
                .soft_clip = 1,
                .ev = 1 },
              target);
    }
  _picks ();
}
