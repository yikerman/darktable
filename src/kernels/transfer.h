/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "curves.h"
#include "hdr.h"

namespace dt
{
struct LinearRGB
{
  RGB
  operator() (const RGB &rgb) const
  {
    return rgb;
  }
};

template <bool Decode> struct HDRTransfer
{
  Halide::GeneratorInput<int> transfer{ Decode ? "input_transfer"
                                               : "work_transfer" };

  RGB
  operator() (const RGB &rgb) const
  {
    return Decode ? decode_hdr (rgb, transfer) : encode_hdr (rgb, transfer);
  }
};

template <bool Source> struct ProfileCurves
{
  Halide::GeneratorInput<Halide::Buffer<float, 1>[3]> luts{
    Source ? "input_luts" : "work_luts"
  };
  Halide::GeneratorInput<float[9]> coeff{ Source ? "input_coeff"
                                                 : "work_coeff" };

  RGB
  operator() (const RGB &v) const
  {
    return apply_trc (v, luts, coeff);
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
