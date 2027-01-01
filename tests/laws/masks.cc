/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// the algebra of masks: identities, order and complements hold for every plane

#include "runtime/masks/draw.h"
#include "tests/laws/options.hpp"
#include "tests/laws/pictures.hpp"
#include "tests/unit/support/host.h"

#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;
using namespace dt::laws;

namespace
{
constexpr sample_format coverage{ color_model::none, channel_role::coverage },
    rgba{ color_model::rgb, channel_role::alpha };
constexpr mask_id a{ 1 }, b{ 2 }, c{ 3 }, none{ 4 }, all{ 5 };
constexpr instance_id producer{ 1 };

constexpr auto replace
    = DT_MASKS_COMBINE_REPLACE,
    maximum = DT_MASKS_COMBINE_MAXIMUM, minimum = DT_MASKS_COMBINE_MINIMUM,
    less = DT_MASKS_COMBINE_DIFFERENCE, sum = DT_MASKS_COMBINE_SUM,
    exclusion = DT_MASKS_COMBINE_EXCLUSION, product = DT_MASKS_COMBINE_PRODUCT,
    screen = DT_MASKS_COMBINE_SCREEN;

mask_member
use (mask_id id, dt_masks_combine_t how = replace)
{
  return { id, how };
}

mask_member
inverse (mask_id id, dt_masks_combine_t how = replace)
{
  return { .child = id, .combine = how, .invert = true };
}

struct algebra
{
  std::uint64_t seed;
  dice d;
  image_buffer picture, candidate;
  coverage_planes planes{};

  explicit algebra (std::uint64_t seed)
      : seed (seed), d (seed),
        picture (noise (d, { 3, -2, d.from (1, 60), d.from (1, 40) }, rgba, {},
                        1, brightness::common)),
        candidate (
            noise (d, picture.bounds (), rgba, {}, 1, brightness::common))
  {
    // nothing and everything are as frequent as in a real mask
    for (const auto id : { a, b, c })
      planes.emplace (
          id,
          plane ([&] { return std::clamp (d.between (-.4, 1.4), 0., 1.); }));
    planes.emplace (none, plane ([] { return 0; }));
    planes.emplace (all, plane ([] { return 1; }));
  }

  image_buffer
  plane (auto value) const
  {
    auto result = image_buffer::allocate (picture.bounds (), coverage);
    const auto r = picture.bounds ();
    for (int y = r.y; y < r.y + r.height; ++y)
      for (int x = r.x; x < r.x + r.width; ++x)
        result (x, y) = float (value ());
    return result;
  }

  std::optional<image_buffer>
  of (const mask &part) const
  {
    return cases::make_coverage (part, picture, &candidate, planes);
  }

  image_buffer
  fold (const mask_group &group, bool invert = false) const
  {
    return present (
        of ({ .producer = producer, .value = group, .invert = invert }));
  }

  [[noreturn]] void
  fail (const std::string &what, std::source_location at) const
  {
    std::fprintf (stderr,
                  "masks.cc:%u: %s\n  repeat: test_LAWS_MASKS --cases 1 "
                  "--seed %llu\n",
                  at.line (), what.c_str (), (unsigned long long)seed);
    std::exit (1);
  }

  void
  same (const image_buffer &x, const image_buffer &y,
        std::source_location at = std::source_location::current ()) const
  {
    const auto most = difference (x, y, picture.bounds ());
    if (most.relative > 3e-7f)
      fail (describe (most), at);
  }
};

void
_combinations (const algebra &m)
{
  const auto &A = *m.planes.at (a), &nothing = *m.planes.at (none),
             &everything = *m.planes.at (all);
  const auto with = [&] (mask_id id, dt_masks_combine_t how)
    { return m.fold ({ use (a), use (id, how) }); };

  for (const auto how : { maximum, less, sum, exclusion, screen })
    {
      m.same (with (none, how), A);
      // so is anything without opacity
      m.same (m.fold ({ use (a), { b, how, true, 0 } }), A);
    }
  for (const auto how : { minimum, product })
    {
      m.same (with (all, how), A);
      m.same (with (none, how), nothing);
    }
  for (const auto how : { maximum, sum, screen, replace })
    m.same (with (all, how), everything);
  m.same (with (all, less), nothing);
  // what only one of them has
  m.same (with (all, exclusion), m.fold ({ inverse (a) }));
  // a member that is off does nothing
  for (const auto how :
       { replace, maximum, minimum, less, sum, exclusion, product, screen })
    m.same (m.fold ({ use (a), { b, how, false } }), A);

  for (const auto how : { maximum, minimum, sum, exclusion, product, screen })
    m.same (m.fold ({ use (a), use (b, how) }),
            m.fold ({ use (b), use (a, how) }));
  for (const auto how : { maximum, minimum, sum, product, screen })
    {
      auto grouped = m;
      grouped.planes.insert_or_assign (none,
                                       m.fold ({ use (b), use (c, how) }));
      m.same (m.fold ({ use (a), use (b, how), use (c, how) }),
              grouped.fold ({ use (a), use (none, how) }));
    }

  // the order counts for a difference, but not among what is taken away
  m.same (m.fold ({ use (a), use (b, less), use (c, less) }),
          m.fold ({ use (a), use (c, less), use (b, less) }));
  m.same (m.fold ({ use (a), use (b, less) }),
          m.fold ({ use (a), inverse (b, product) }));
}

void
_complements (const algebra &m)
{
  const auto &A = *m.planes.at (a);
  auto turned = m;
  turned.planes.insert_or_assign (b, m.fold ({ inverse (a) }));
  m.same (turned.fold ({ inverse (b) }), A);
  m.same (turned.fold ({ use (b) }, true), A);

  m.same (m.fold ({ use (a), use (b, maximum) }, true),
          m.fold ({ inverse (a), inverse (b, minimum) }));
  m.same (m.fold ({ use (a), use (b, screen) }, true),
          m.fold ({ inverse (a), inverse (b, product) }));
}

// any mask is between 0 and 1, and its opacity scales it
void
_ranges (algebra &m)
{
  constexpr mask_id members[]{ a, b, c };
  auto part = any_mask (m.d, producer, members);
  part.enabled = true;
  const auto made = m.of (part);
  if (!made)
    return; // no member is on
  const auto opacity = std::exchange (part.opacity, 1);
  auto scaled = present (m.of (part));
  const auto r = made->bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      {
        if (!(scaled (x, y) >= 0 && scaled (x, y) <= 1))
          m.fail ("a mask is " + std::to_string (scaled (x, y)),
                  std::source_location::current ());
        scaled (x, y) *= opacity;
      }
  m.same (*made, scaled);
}

// a feathered edge follows the light in its reach and no other, however bright
void
_feathered (algebra &m)
{
  const pixel_rect frame{ 0, 0, 300, 20 };
  const auto dark = noise (m.d, frame, rgba, {}, 1, brightness::common);
  mask part{ producer, .5f };
  part.value = any_mask (m.d, producer, {}).value;
  if (std::holds_alternative<parametric> (part.value)
      || std::holds_alternative<threshold> (part.value))
    part.value = ellipse{ { .5f, .5f }, .4f, .3f };
  part.refine.feather = m.d.number (.5, 40);
  // the means of a guided filter, and then those of its coefficients
  const int reach = 2 * feather_radius (part.refine.feather, 1, frame);
  const pixel_rect kept{ reach + 1, 0, frame.width - reach - 1, frame.height };
  const auto bright
      = replaced_outside (dark, { 1, 0, 299, 20 }, m.d, brightness::sun);
  const auto on = [&] (const image_buffer &guide)
    { return present (cases::make_coverage (part, guide, nullptr, {})); };
  const auto most = difference (on (dark), on (bright), kept);
  if (most.relative > 0)
    m.fail ("light beside, feather " + std::to_string (part.refine.feather)
                + ", " + describe (most),
            std::source_location::current ());
}

// without coverage nothing changes in any mode, and with all of it the normal
// mode shows the result. a reversed mode takes the result for the input.
// alpha is never blended
void
_blending (algebra &m)
{
  const auto r = m.candidate.bounds ();
  auto wanted = image_buffer::allocate (r, rgba, m.candidate.grid ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int channel = 0; channel < 4; ++channel)
        wanted (x, y, channel)
            = (channel == 3 ? m.picture : m.candidate) (x, y, channel);
  instance item{ producer, {} };
  const auto blended = [&]
    { return cases::blend_scene (m.picture, m.candidate, item, m.planes); };
  m.same (blended (), wanted);
  item.coverage = all;
  m.same (blended (), wanted);
  for (unsigned mode = 0; mode < 0x100; ++mode)
    for (const unsigned turned : { 0u, unsigned (DEVELOP_BLEND_REVERSE) })
      {
        item.mode = dt_develop_blend_mode_t (mode | turned);
        if (!supports_blend (item.mode))
          continue;
        item.blend_ev = m.d.number (-3, 3);
        item.coverage = none;
        item.opacity = m.d.number (0, 1);
        const auto &below = turned ? wanted : m.picture;
        m.same (blended (), below);
        item.coverage = all;
        item.opacity = 0;
        m.same (blended (), below);
      }
}

// a drawn shape covers the same part of the picture at any size
void
_shapes (algebra &m)
{
  const auto shape = any_shape (m.d);
  const auto drawn = [&] (pixel_rect r, double scale)
    {
      return on_host (
          [&] (device_chain &chain)
            { return draw_shape (chain, shape, r, r, { scale }); });
    };
  const auto large = drawn ({ 0, 0, 160, 120 }, 1),
             small = drawn ({ 0, 0, 80, 60 }, .5);
  // an edge can be sharper than a sample
  const auto off = most_differ_by (halved (large), small, small.bounds ());
  if (off > .1f)
    m.fail (std::to_string (off) + " at half the size, "
                + describe (operation_fields{ { "shape", shape } }),
            std::source_location::current ());
}
}

int
main (int argc, char **argv)
{
  const auto run = parse_effort ({ argv + 1, argv + argc });
  if (!run)
    return 2;
  for (int i = 0; i < run->cases; ++i)
    {
      algebra m (run->seed + i);
      _combinations (m);
      _complements (m);
      _ranges (m);
      _feathered (m);
      _blending (m);
      _shapes (m);
    }
}
