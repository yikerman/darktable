/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/negadoctor/settings.h"
#include "runtime/analysis.h"

namespace dt::ops
{
enum class film_pick
{
  base,
  shadows,
  illuminant,
  dmax,
  offset,
  black,
  exposure
};
negadoctor_settings sample_film (negadoctor_settings, film_pick,
                                 const picker_values &);
negadoctor_settings choose_film_color (negadoctor_settings, film_pick,
                                       negadoctor_settings::rgb);
negadoctor_settings::rgb film_swatch (const negadoctor_settings &, film_pick);
}
