/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>
#include <array>
#include <cfloat>

namespace dt
{
inline Halide::Expr
tea_noise (Halide::Expr x, Halide::Expr y)
{
  using namespace Halide;
  Expr a = cast<uint32_t> (x), b = cast<uint32_t> (y);
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++)
    {
      sum += 0x9e3779b9u;
      a += ((b << 4) + Expr (0xa341316cu)) ^ (b + Expr (sum))
           ^ ((b >> 5) + Expr (0xc8013ea4u));
      b += ((a << 4) + Expr (0xad90777du)) ^ (a + Expr (sum))
           ^ ((a >> 5) + Expr (0x7e95761eu));
    }
  const Expr u = cast<float> (a) * 0x1p-32f;
  return select (u < .5f, sqrt (2.f * u) - 1.f, 1.f - sqrt (2.f * (1.f - u)));
}

using NoiseState = std::array<Halide::Expr, 4>;

// Metal and shader model 5 cannot widen a 32-bit product. Form its
// high word in base 2^16, carrying the middle terms separately
inline Halide::Expr
multiply_high (Halide::Expr a, Halide::Expr b)
{
  using namespace Halide;
  const Expr x = a & 65535, y = a >> 16, u = b & 65535, v = b >> 16;
  const Expr middle = y * u + ((x * u) >> 16);
  return y * v + (middle >> 16) + (((middle & 65535) + x * v) >> 16);
}

// splitmix32 uses a 64-bit seed in develop/noise_generator.h
inline Halide::Expr
splitmix32 (Halide::Expr a, Halide::Expr b = 1)
{
  using namespace Halide;
  a = cast<uint32_t> (a);
  b = cast<uint32_t> (b);
  const auto upper = [] (Expr lo, Expr hi, Expr factor_lo, Expr factor_hi)
    {
      return multiply_high (lo, factor_lo) + hi * factor_lo + lo * factor_hi;
    };
  const Expr hi = multiply_high (a, b);
  const Expr lo = (a * b) ^ (hi >> 1);
  const Expr mix_lo = lo * Expr (0x799705f5u);
  const Expr mix_hi = upper (lo, hi, Expr (0x799705f5u), Expr (0x62a9d9edu));
  return upper (mix_lo ^ ((mix_lo >> 28) | (mix_hi << 4)),
                mix_hi ^ (mix_hi >> 28), Expr (0xc88c35b3u),
                Expr (0xcb24d0a5u));
}

inline Halide::Expr
xoshiro128plus (NoiseState &state)
{
  using namespace Halide;
  const Expr result = state[0] + state[3];
  const Expr t = state[1] << 9;
  state[2] = state[2] ^ state[0];
  state[3] = state[3] ^ state[1];
  state[1] = state[1] ^ state[2];
  state[0] = state[0] ^ state[3];
  state[2] = state[2] ^ t;
  state[3] = (state[3] << 11) | (state[3] >> 21);
  return cast<float> (result >> 8) * 0x1p-24f;
}

inline NoiseState
noise_state (Halide::Expr i, Halide::Expr j)
{
  NoiseState state = { splitmix32 (j + 1), splitmix32 (j + 1, i + 3),
                       splitmix32 (1337), splitmix32 (666) };
  for (int k = 0; k < 4; ++k)
    xoshiro128plus (state);
  return state;
}

inline Halide::Expr
box_muller (Halide::Expr u1, Halide::Expr u2, Halide::Expr flip)
{
  using namespace Halide;
  const Expr angle = 6.28318530717958647693f * u2;
  return sqrt (-2.f * log (max (u1, FLT_MIN)))
         * select (cast<bool> (flip), cos (angle), sin (angle));
}

inline Halide::Expr
gaussian_noise (Halide::Expr mu, Halide::Expr sigma, Halide::Expr flip,
                NoiseState &state)
{
  const Halide::Expr u1 = xoshiro128plus (state);
  const Halide::Expr u2 = xoshiro128plus (state);
  return box_muller (u1, u2, flip) * sigma + mu;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
