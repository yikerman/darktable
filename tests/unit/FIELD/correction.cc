/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/edit.h"
#include <cmath>
#include <limits>

using namespace dt;
using enum exposure_field;

int
main ()
{
  const exposure_facts facts{ 1, 2, true };
  const auto defaults = default_exposure (true, true, false, .3f);
  if (defaults.ev != 1 || !defaults.compensate_bias
      || !defaults.compensate_highlights || defaults.black != -1.f / 4096)
    return 1;
  const auto second = default_exposure (false, true, false, .3f);
  if (second.ev != 0 || second.compensate_bias || second.compensate_highlights)
    return 2;

  // black stays below 2^-ev, whatever the camera did. the field that was
  // asked for wins
  auto e = defaults;
  e = change_exposure (e, black, .99f, facts).value ();
  if (e.black != .99f || e.ev != 0)
    return 3;
  e = change_exposure (e, ev, 1, facts).value ();
  if (e.ev != 1 || e.black != .5f - .01f)
    return 4;
  auto other = change_exposure (e, compensate_bias, 0, facts).value ();
  if (other.compensate_bias || other.ev != 1 || other.black != e.black)
    return 5;

  if (change_exposure (e, deflicker, 1, {}))
    return 6;
  other = change_exposure (e, deflicker, 1, facts).value ();
  if (!other.deflicker || other.ev != e.ev || other.black != e.black)
    return 7;
  if (change_exposure (e, ev, std::numeric_limits<float>::quiet_NaN (), facts))
    return 10;

  const auto at = [] (exposure_transform t, float in)
    { return (in - t.black) * t.scale; };
  const auto near = [] (float a, float b)
    { return std::abs (a - b) <= 1e-5f * std::abs (b); };
  const exposure_settings plain{ .ev = -1,
                                 .black = .5f,
                                 .compensate_highlights = false };
  // 2^-ev becomes white and the black 0
  const auto own = resolve_exposure (plain, facts);
  if (at (own, .5f) != 0 || !near (at (own, 2), 1))
    return 8;
  // compensation multiplies the result, for any value that a file can hold
  for (const float bias : { -5.f, -2.f, 3.f, 5.f })
    for (const float highlights : { 0.f, 1.f, 4.f })
      {
        auto c = plain;
        c.compensate_bias = c.compensate_highlights = true;
        const auto gained = resolve_exposure (c, { bias, highlights });
        if (!near (at (gained, 1.5f),
                   std::exp2 (highlights - bias) * at (own, 1.5f)))
          return 9;
      }
  // so does what was measured, in place of the manual exposure
  auto automatic = plain;
  automatic.deflicker = true;
  const auto measured = resolve_exposure (automatic, facts, -1);
  if (measured.black != .5f || !near (measured.scale, .5f))
    return 11;
}
