/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gamut.h"
#include "jzazbz.h"
#include "pointwise.h"
#include "ucs.h"

namespace
{
using namespace Halide;
using dt::RGB;

constexpr float to_lms[] = { .95f, .05f, 0.f, .38f, .62f, 0.f, 0.f, .03f, .97f };
constexpr float to_grading[] = { 1.08771930f, -.0877193f, 0.f,
                                 -.66666667f, 1.66666667f, 0.f,
                                 .02061856f, -.05154639f, 1.03092784f };
constexpr float to_xyz[] = { 1.80794659f, .61783960f, -.12546960f,
                            -1.29971660f, .39595453f, .20478038f,
                             .34785879f, -.04104687f, 1.74274183f };

static Expr _luminance(const RGB &lms)
{
  return .68990272f * lms[0] + .34832189f * lms[1];
}

static RGB _lms_to_yrg(RGB lms)
{
  const Expr Y = _luminance(lms);
  const Expr sum = lms[0] + lms[1] + lms[2];
  for(auto &v : lms) v = select(sum == 0.f, 0.f, v / sum);
  const RGB rgb = dt::transform(to_grading, lms);
  return { Y, rgb[0], rgb[1] };
}

static RGB _yrg_to_lms(const RGB &yrg)
{
  RGB lms = dt::transform(to_lms, { yrg[1], yrg[2], 1.f - yrg[1] - yrg[2] });
  const Expr denom = _luminance(lms);
  const Expr scale = select(denom == 0.f, 0.f, yrg[0] / denom);
  for(auto &v : lms) v *= scale;
  return lms;
}

template<typename Weights>
static Expr _dot(const RGB &v, const Weights &weights)
{
  return v[0] * weights[0] + v[1] * weights[1] + v[2] * weights[2];
}

template<bool Jz>
class ColorBalanceRGB : public Generator<ColorBalanceRGB<Jz>>
{
public:
  template<typename T> using Input = GeneratorInput<T>;

  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> gamut{ "gamut" };
  Input<float[9]> from_pipe{ "from_pipe" }, to_pipe{ "to_pipe" };
  Input<float[3]> offset{ "offset" }, shadows{ "shadows" }, midtones{ "midtones" }, highlights{ "highlights" };
  Input<float> midtones_y{ "midtones_y" };
  Input<float> shadows_weight{ "shadows_weight" }, midtones_weight{ "midtones_weight" };
  Input<float> highlights_weight{ "highlights_weight" }, mask_gray{ "mask_gray" };
  Input<float> white{ "white" }, gray{ "gray" }, contrast{ "contrast" }, lightness{ "lightness" };
  Input<float> cosine{ "cosine" }, sine{ "sine" }, vibrance{ "vibrance" };
  Input<float> global_chroma{ "global_chroma" }, global_sat{ "global_sat" }, global_brilliance{ "global_brilliance" };
  Input<float[3]> chroma{ "chroma" }, saturation{ "saturation" }, brilliance{ "brilliance" };
  Input<int> display{ "display" }, size{ "size" }, origin_x{ "origin_x" }, origin_y{ "origin_y" };
  Input<float[3]> checker_1{ "checker_1" }, checker_2{ "checker_2" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  RGB opacity(Expr Y)
  {
    const Expr delta = pow(Y, .4101205819200422f) - mask_gray;
    const Expr alpha = 1.f / (1.f + exp(delta / mask_gray * shadows_weight));
    const Expr beta = 1.f / (1.f + exp(-delta / mask_gray * highlights_weight));
    const Expr middle = (1.f - alpha) * (1.f - beta);
    return { alpha, 8.f * exp(-.25f * delta * delta * midtones_weight) * middle * middle, beta };
  }

  RGB rotate(const RGB &yrg, const RGB &mask)
  {
    constexpr float red = .21902143f, green = .54371398f;
    const Expr r = yrg[1] - red, g = yrg[2] - green;
    const Expr c = sqrt(r * r + g * g);
    const Expr boost = global_chroma + _dot(mask, chroma) + vibrance * (1.f - pow(c, abs(vibrance)));

    // rotate and scale the vector from the white point, then bound its length
    // by the three sides of the Filmlight chromaticity triangle
    const Expr dr = cosine * r - sine * g, dg = sine * r + cosine * g;
    Expr scale = max(1.f + boost, 0.f);
    scale = select(scale * dr < -red, -red / dr, scale);
    scale = select(scale * dg < -green, -green / dg, scale);
    scale = select(scale * (dr + dg) > 1.f - red - green, (1.f - red - green) / (dr + dg), scale);
    return { yrg[0], red + scale * dr, green + scale * dg };
  }

  RGB grade(const RGB &yrg, const RGB &mask)
  {
    RGB rgb = dt::transform(to_grading, _yrg_to_lms(rotate(yrg, mask)));
    for(int i = 0; i < 3; i++)
    {
      const Expr slope = (1.f - mask[2]) * (1.f - mask[0] + mask[0] * shadows[i]) + mask[2] * highlights[i];
      const Expr v = (rgb[i] + offset[i]) * slope;
      rgb[i] = pow(abs(v) / white, midtones[i]) * select(v < 0.f, -white, white);
    }
    RGB adjusted = _lms_to_yrg(dt::transform(to_lms, rgb));
    const Expr Y = white * pow(max(adjusted[0] / white, 0.f), midtones_y);
    adjusted[0] = gray * pow(Y / gray, contrast);
    return dt::transform(to_xyz, _yrg_to_lms(adjusted));
  }

  RGB jz_adjust(const RGB &xyz, Expr saturation_boost, Expr brilliance_boost)
  {
    const RGB jab = dt::xyz_to_jzazbz(xyz);
    const Expr h = atan2(jab[2], jab[1]);
    const Expr c = sqrt(jab[1] * jab[1] + jab[2] * jab[2]);
    const Expr t = atan2(c, jab[0]);
    const Expr cos_t = cos(t), sin_t = sin(t);
    const Expr radius = jab[0] * cos_t + c * sin_t;
    const Expr tangent = radius * clamp(t * saturation_boost, -t, 1.5707963267948966f - t);
    const Expr radial = max(radius * (1.f + brilliance_boost), 0.f);
    const Expr J = max(radial * cos_t - tangent * sin_t, 0.f);
    const Expr C = max(radial * sin_t + tangent * cos_t, 0.f);
    const Expr limit = dt::lookup_gamut(gamut, h);
    const Expr sat = select(J > 0.f, dt::soft_clip(C / J, .8f * limit, limit), limit);
    const Expr jz = .5f * (J + select(sat > 0.f, C / sat, J));
    const Expr cz = dt::clip_jz_chroma(jz, .5f * (C + J * sat), cos(h), sin(h));
    return dt::jzazbz_to_xyz({ jz, cz * cos(h), cz * sin(h) });
  }

  RGB ucs_adjust(const RGB &xyz, Expr saturation_boost, Expr brilliance_boost)
  {
    const RGB jch = dt::xyz_to_ucs(xyz, lightness);
    const Expr c = jch[1], b = dt::ucs_brightness(jch[0], c);
    const Expr radius = sqrt(c * c + b * b);
    const Expr sin_t = select(radius > 0.f, c / radius, 0.f);
    const Expr cos_t = select(radius > 0.f, b / radius, 0.f);
    const Expr P = max(c, FLT_MIN);
    const Expr W = sin_t * c + cos_t * b;
    const Expr limit = sqrt(P * P + W * W) / P;
    const Expr a = dt::soft_clip(max(1.f + saturation_boost, 0.f), .5f * limit, limit);
    const Expr tangent = (a - 1.f) * P;
    const Expr radial = sqrt(P * P * (1.f - a * a) + W * W) * max(1.f + brilliance_boost, 0.f);
    const Expr C = max(cos_t * tangent + sin_t * radial, 0.f);
    const Expr B = max(cos_t * radial - sin_t * tangent, 0.f);
    const Expr J = dt::ucs_lightness(B, C);
    const Expr boundary = dt::ucs_chroma(J * lightness, dt::lookup_gamut(gamut, jch[2]), lightness);
    const Expr max_sat = dt::ucs_saturation(boundary, dt::ucs_brightness(J, boundary));
    const Expr chroma_out = B * dt::soft_clip(dt::ucs_saturation(C, B), .8f * max_sat, max_sat);
    return dt::ucs_to_xyz({ dt::ucs_lightness(B, chroma_out), chroma_out, jch[2] }, lightness);
  }

  void generate()
  {
    Var x, y, c;
    RGB rgb;
    for(int i = 0; i < 3; i++) rgb[i] = max(input(x, y, i), 0.f);
    RGB yrg = _lms_to_yrg(dt::transform(from_pipe, rgb));
    yrg[0] = max(yrg[0], 0.f);
    const RGB mask = opacity(yrg[0]);
    const RGB graded = grade(yrg, mask);
    const Expr sat = global_sat + _dot(mask, saturation);
    const Expr bri = global_brilliance + _dot(mask, brilliance);
    const RGB adjusted = Jz ? jz_adjust(graded, sat, bri) : ucs_adjust(graded, sat, bri);
    RGB out = dt::transform(to_pipe, adjusted);
    const Expr even = (((x - origin_x) / size + (y - origin_y) / size) & 1) == 0;
    const Expr amount = select(display == 1, mask[0], display == 2, mask[1], mask[2]);
    for(int i = 0; i < 3; i++)
    {
      const Expr color = select(even, checker_2[i], checker_1[i]);
      const Expr value = max(out[i], 0.f);
      out[i] = select(display != 0, lerp(color, value, amount), value);
    }
    output(x, y, c) = mux(c, { out[0], out[1], out[2], select(display != 0, 1.f, 0.f) });
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorBalanceRGB<true>, dt_colorbalancergb_jz)
HALIDE_REGISTER_GENERATOR(ColorBalanceRGB<false>, dt_colorbalancergb_ucs)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
