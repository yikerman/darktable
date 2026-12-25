/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/exposure_edit.h"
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

  instance disabled{ instance_id{ 1 }, defaults, false };
  auto &e = std::get<exposure> (disabled.params);
  e = change_exposure (e, black, .49f, facts).value ();
  if (e.black != .49f || e.ev != 0 || disabled.enabled)
    return 3;
  e = change_exposure (e, ev, 1, facts).value ();
  if (e.ev != 1 || e.black != .25f - .01f)
    return 4;
  e = change_exposure (e, compensate_bias, 0, facts).value ();
  if (e.compensate_bias || e.ev != 1 || e.black != .125f - .01f)
    return 5;

  if (change_exposure (e, deflicker, 1, {}))
    return 6;
  e = change_exposure (e, deflicker, 1, facts).value ();
  e = change_exposure (e, black, .75f, facts).value ();
  if (e.black != .75f || e.ev != 1 || resolve_exposure (e, facts))
    return 7;
  const auto measured = resolve_exposure (e, facts, -1).value ();
  if (measured.black != .75f || std::abs (measured.scale - .8f) > 1e-6f)
    return 8;
  e = change_exposure (e, deflicker, 0, facts).value ();
  if (e.ev != 1 || e.black != .125f - .01f)
    return 9;
  if (change_exposure (e, ev, std::numeric_limits<float>::quiet_NaN (), facts))
    return 10;
  if (std::abs (resolve_exposure (e, facts)->scale - 100) > .001f)
    return 11;
}
