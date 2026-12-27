/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/gamut.h"
#include "core/contract.hpp"
#include "dt_hl_jz_gamut_cpu.h"
#include "dt_hl_ucs_gamut_cpu.h"
#include "runtime/matrix.h"
#include "runtime/point.h"

namespace dt
{
// CAT16, common/chromatic_adaptation.h
constexpr cmsMAT3 d65{ { { { .989466254, -.0400304626, .0440530317 } },
                         { { -.00540518733, 1.00666069, -.00175551955 } },
                         { { -.000403920992, .015076803, 1.30210211 } } } };

cmsMAT3
working_to_d65 (dt_colorspaces_color_profile_type_t working)
{
  return product (d65, matrix_of (working_profile (working).to_xyz));
}

cmsMAT3
working_from_d65 (dt_colorspaces_color_profile_type_t working)
{
  return product (matrix_of (working_profile (working).from_xyz),
                  inverse (d65));
}

std::array<float, 9>
working_to_lms (dt_colorspaces_color_profile_type_t working)
{
  // CIE 2006, common/colorspaces_inline_conversions.h:989
  constexpr cmsMAT3 lms{ { { { .257085, .859943, -.031061 } },
                           { { -.394427, 1.1758, .106423 } },
                           { { .064856, -.07625, .559067 } } } };
  return columns (product (lms, working_to_d65 (working)));
}

static gamut_table
_gamut (dt_colorspaces_color_profile_type_t working, bool jz)
{
  const auto m = columns (working_to_d65 (working));
  auto lut = std::make_shared<Halide::Runtime::Buffer<float>> (512);
  const auto build = jz ? dt_hl_jz_gamut_cpu : dt_hl_ucs_gamut_cpu;
  if (build (m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
             lut->raw_buffer ()))
    throw std::runtime_error ("cannot prepare working gamut");
  return lut;
}

const gamut_table &
gamut_boundary (dt_colorspaces_color_profile_type_t working,
                saturation_formula formula)
{
  const bool jz = formula == saturation_formula::jzazbz;
  // one immutable boundary per working profile and uniform space
  switch (working)
    {
    case DT_COLORSPACE_LIN_REC709:
      {
        static const gamut_table ucs
            = _gamut (DT_COLORSPACE_LIN_REC709, false);
        if (!jz)
          return ucs;
        static const gamut_table legacy
            = _gamut (DT_COLORSPACE_LIN_REC709, true);
        return legacy;
      }
    case DT_COLORSPACE_LIN_REC2020:
      {
        static const gamut_table ucs
            = _gamut (DT_COLORSPACE_LIN_REC2020, false);
        if (!jz)
          return ucs;
        static const gamut_table legacy
            = _gamut (DT_COLORSPACE_LIN_REC2020, true);
        return legacy;
      }
    case DT_COLORSPACE_PROPHOTO_RGB:
      {
        static const gamut_table ucs
            = _gamut (DT_COLORSPACE_PROPHOTO_RGB, false);
        if (!jz)
          return ucs;
        static const gamut_table legacy
            = _gamut (DT_COLORSPACE_PROPHOTO_RGB, true);
        return legacy;
      }
    default:
      broken_contract ("invalid working space");
    }
}
}
