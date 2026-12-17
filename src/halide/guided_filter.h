/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "box.h"
#include "color.h"

#include <cfloat>

namespace dt
{
// the three guide channels define a local linear model for the scalar signal
template<typename Image>
Halide::Func guided_filter(const Halide::Target &target, const Image &image,
                           Halide::Func guide, Halide::Func signal, Halide::Expr radius,
                           Halide::Expr sqrt_eps, Halide::Expr weight, Halide::Expr low, Halide::Expr high)
{
  using namespace Halide;
  Var x, y, c;
  const Expr s = signal(x, y);
  const Expr r = weight * guide(x, y, 0), g = weight * guide(x, y, 1), b = weight * guide(x, y, 2);
  Func values, products, pairs;
  values(x, y, c) = mux(c, { s, r, g, b });
  products(x, y, c) = mux(c, { s * r, s * g, s * b });
  pairs(x, y, c) = mux(c, { r * r, r * g, r * b, g * g, g * b, b * b });

  const Func mean = box_mean(target, image, values, radius, 4, 1);
  const Func cross = box_mean(target, image, products, radius, 3, 1);
  const Func second = box_mean(target, image, pairs, radius, 6, 1);
  const Expr S = mean(x, y, 0), R = mean(x, y, 1), G = mean(x, y, 2), B = mean(x, y, 3);
  const RGB cov = { cross(x, y, 0) - S * R, cross(x, y, 1) - S * G, cross(x, y, 2) - S * B };
  const Expr eps = sqrt_eps * sqrt_eps;
  const Expr rr = second(x, y, 0) - R * R + eps, rg = second(x, y, 1) - R * G;
  const Expr rb = second(x, y, 2) - R * B, gg = second(x, y, 3) - G * G + eps;
  const Expr gb = second(x, y, 4) - G * B, bb = second(x, y, 5) - B * B + eps;

  // the covariance matrix and its adjugate are symmetric. A singular
  // neighborhood uses the constant model equal to the signal mean
  const Expr a00 = gg * bb - gb * gb, a01 = rb * gb - rg * bb, a02 = rg * gb - rb * gg;
  const Expr a11 = rr * bb - rb * rb, a12 = rb * rg - rr * gb, a22 = rr * gg - rg * rg;
  const Expr det = rr * a00 + rg * a01 + rb * a02;
  const std::array<Expr, 9> adj = { a00, a01, a02, a01, a11, a12, a02, a12, a22 };
  RGB slope = transform(adj, cov);
  for(auto &v : slope) v = select(abs(det) > 4.f * FLT_EPSILON, v / det, 0.f);
  const Expr intercept = S - R * slope[0] - G * slope[1] - B * slope[2];
  Func model;
  model(x, y, c) = mux(c, { slope[0], slope[1], slope[2], intercept });
  const Func coefficients = box_mean(target, image, model, radius, 4, 1);
  Func filtered;
  filtered(x, y) = clamp(r * coefficients(x, y, 0) + g * coefficients(x, y, 1)
                          + b * coefficients(x, y, 2) + coefficients(x, y, 3), low, high);

  model.compute_root().bound(c, 0, 4).reorder(c, x, y).unroll(c);
  filtered.compute_root();
  if(target.has_gpu_feature())
  {
    Var xi, yi;
    model.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    filtered.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
  }
  else
  {
    model.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
    filtered.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
  }
  return filtered;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
