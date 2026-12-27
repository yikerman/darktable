/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "color.h"

namespace
{
using namespace Halide;
Expr
_mirror (Expr x, Expr n)
{
  const Expr end = n - 1;
  return clamp (end - abs ((x % max (2 * end, 1)) - end), 0, end);
}

Expr
_luma (auto &pixel, Expr x, Expr y)
{
  return .2126f * pixel (x, y, 0) + .7152f * pixel (x, y, 1)
         + .0722f * pixel (x, y, 2);
}

void
_rgba (auto &buf)
{
  buf.dim (0).set_stride (4);
  buf.dim (2).set_bounds (0, 4).set_stride (1);
}

class Shadows : public Generator<Shadows>
{
public:
  Input<Buffer<float, 3>> image{ "image" };
  Output<Buffer<int, 1>> dark{ "dark" };
  void
  generate ()
  {
    _rgba (image);
    const Expr w = (image.dim (0).extent () + 15) / 16,
               h = (image.dim (1).extent () + 15) / 16;
    RDom r (0, w, 0, h);
    Var i;
    dark (i) = cast<int> (
        sum (select (_luma (image, image.dim (0).min () + 16 * r.x,
                            image.dim (1).min () + 16 * r.y)
                         < .005f,
                     1, 0))
            * 10
        >= w * h);
  }
};

class Pack : public Generator<Pack>
{
public:
  Input<Buffer<float, 3>> image{ "image" };
  Input<int> left{ "left" }, top{ "top" };
  Input<bool> boost{ "boost" };
  Output<Buffer<float, 3>> tensor{ "tensor" };
  Var x, y, c;
  void
  generate ()
  {
    _rgba (image);
    auto site = [&] (Expr p, int axis)
      {
        return image.dim (axis).min ()
               + _mirror (p, image.dim (axis).extent ());
      };
    const Expr v
        = clamp (image (site (x + left, 0), site (y + top, 1), c), 0.f, 1.f);
    tensor (x, y, c) = dt::encode_srgb (select (boost, sqrt (v), v));
  }
  void
  schedule ()
  {
    tensor.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Unpack : public Generator<Unpack>
{
public:
  Input<Buffer<float, 3>> tensor{ "tensor" }, image{ "image" };
  Input<int> left{ "left" }, top{ "top" }, scale{ "scale" };
  Input<bool> boost{ "boost" };
  Output<Buffer<float, 3>> pixels{ "pixels" };
  Var x, y, c;
  void
  generate ()
  {
    _rgba (image);
    _rgba (pixels);
    Expr u = x - image.dim (0).min (), v = y - image.dim (1).min ();
    Expr q
        = dt::decode_srgb (max (0.f, tensor (u - left, v - top, min (c, 2))));
    auto site = [&] (Expr p, int axis)
      {
        return image.dim (axis).min ()
               + clamp (p / scale, 0, image.dim (axis).extent () - 1);
      };
    pixels (x, y, c) = select (c == 3, image (site (u, 0), site (v, 1), 3),
                               boost, q * q, q);
  }
  void
  schedule ()
  {
    pixels.bound (c, 0, 4)
        .reorder (c, x, y)
        .unroll (c)
        .parallel (y)
        .vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Recover : public Generator<Recover>
{
public:
  Input<Buffer<float, 3>> original{ "original" }, restored{ "restored" };
  Input<bool> preserve{ "preserve" };
  Input<float> detail{ "detail" };
  Output<Buffer<float, 3>> output{ "output" };
  Var x, y, c;
  Func base, residual, stats;
  std::array<Func, 5> smooth;
  void
  generate ()
  {
    _rgba (original);
    _rgba (restored);
    _rgba (output);
    const Expr w = original.dim (0).extent (), h = original.dim (1).extent ();
    const Expr x0 = original.dim (0).min (), y0 = original.dim (1).min ();
    Func inside;
    Expr valid = cast<bool> (1);
    for (int i = 0; i < 3; ++i)
      valid = valid && original (x, y, i) >= -.01f
              && original (x, y, i) <= 1.01f;
    inside (x, y) = valid;
    RDom r (-2, 5, -2, 5);
    const Expr u = x0 + _mirror (x + r.x - x0, w),
               v = y0 + _mirror (y + r.y - y0, h);
    const Expr count = sum (select (inside (u, v), 1.f, 0.f));
    const Expr luminance
        = sum (select (inside (u, v), _luma (restored, u, v), 0.f));
    const Expr change = select (
        count > 0.f, luminance / count - _luma (original, x, y), 0.f);
    base (x, y, c) = select (preserve && !inside (x, y),
                             original (x, y, c) + change, restored (x, y, c));
    residual (x, y) = _luma (original, x, y) - _luma (base, x, y);
    RDom p (x0, w, y0, h);
    Expr sample = cast<double> (residual (p.x, p.y));
    stats () = Tuple (cast<double> (0), cast<double> (0));
    stats () = Tuple (stats ()[0] + sample, stats ()[1] + sample * sample);
    Expr mean = stats ()[0] / (w * h);
    Expr sigma = cast<float> (
        sqrt (max (stats ()[1] / (w * h) - mean * mean, cast<double> (0))));
    // five undecimated wavelet bands of the luminance residual,
    // common/dwt.c:386-541
    Func prior = residual;
    Expr recovered = 0.f;
    constexpr std::array factors{ .25f, .15f, .05f, .02f, .01f };
    for (int level = 0; level < 5; ++level)
      {
        const Expr dx = min (1 << level, w - 1), dy = min (1 << level, h - 1);
        auto column = [&] (Expr i)
          {
            return prior (i, y0 + _mirror (y - y0 - dy, h))
                   + 2.f * prior (i, y)
                   + prior (i, y0 + _mirror (y - y0 + dy, h));
          };
        auto &next = smooth[level];
        next (x, y)
            = (column (x0 + _mirror (x - x0 - dx, w)) + 2.f * column (x)
               + column (x0 + _mirror (x - x0 + dx, w)))
              / 16.f;
        const Expr difference = prior (x, y) - next (x, y);
        const Expr threshold = sigma * factors[level];
        recovered += max (difference - threshold, 0.f)
                     + min (difference + threshold, 0.f);
        prior = next;
      }
    output (x, y, c)
        = select (c == 3, original (x, y, c),
                  base (x, y, c) + detail * (recovered + prior (x, y)));
  }
  void
  schedule ()
  {
    base.compute_root ().parallel (y);
    residual.compute_root ().parallel (y);
    stats.compute_root ();
    for (auto &band : smooth)
      band.compute_root ().parallel (y).vectorize (x, 8,
                                                   TailStrategy::GuardWithIf);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c).parallel (y);
  }
};

class BayerPack : public Generator<BayerPack>
{
public:
  Input<Buffer<float, 3>> raw{ "raw" };
  Input<int> left{ "left" }, top{ "top" };
  Input<float[3]> wb{ "wb" };
  Output<Buffer<float, 3>> tensor{ "tensor" };
  Var x, y, c;
  void
  generate ()
  {
    auto site = [&] (Expr p, int axis)
      {
        return raw.dim (axis).min () + _mirror (p, raw.dim (axis).extent ());
      };
    tensor (x, y, c) = raw (site (2 * x + left + (c & 1), 0),
                            site (2 * y + top + (c >> 1), 1), 0)
                       * mux (c, { wb[0], wb[1], wb[1], wb[2] });
  }
  void
  schedule ()
  {
    tensor.parallel (y);
  }
};

class BayerUnpack : public Generator<BayerUnpack>
{
public:
  Input<Buffer<float, 3>> raw{ "raw" }, packed{ "packed" }, rgb{ "rgb" };
  Input<int> left{ "left" }, top{ "top" };
  Input<uint32_t> filters{ "filters" };
  Input<float[3]> wb{ "wb" };
  Input<float> strength{ "strength" };
  Input<bool> match{ "match" };
  Output<Buffer<float, 3>> result{ "result" };
  Var x, y, c;
  Func gain;
  void
  generate ()
  {
    RDom p (0, packed.dim (0).extent (), 0, packed.dim (1).extent ());
    RDom r (0, rgb.dim (0).extent (), 0, rgb.dim (1).extent (), 0, 3);
    Expr a = sum (cast<double> (
                 packed (p.x, p.y, 0)
                 + .5f * (packed (p.x, p.y, 1) + packed (p.x, p.y, 2))
                 + packed (p.x, p.y, 3)))
             * 4;
    Expr b = sum (cast<double> (rgb (r.x, r.y, r.z)));
    gain () = select (match && abs (b) > 1.e-6f * abs (a), cast<float> (a / b),
                      1.f);
    const Expr ch = dt::bayer_color (x, y, filters);
    const Expr v = rgb (x - raw.dim (0).min () - left,
                        y - raw.dim (1).min () - top, clamp (ch, 0, 2))
                   * gain () / mux (ch, { wb[0], wb[1], wb[2] });
    result (x, y, c) = lerp (raw (x, y, c), v, strength);
  }
  void
  schedule ()
  {
    gain.compute_root ();
    result.parallel (y);
  }
};

Expr
_linear (Expr u, Expr v, auto fetch)
{
  Expr i = cast<int> (floor (u)), j = cast<int> (floor (v));
  return lerp (lerp (fetch (i, j), fetch (i + 1, j), u - i),
               lerp (fetch (i, j + 1), fetch (i + 1, j + 1), u - i), v - j);
}

class BayerCodes : public Generator<BayerCodes>
{
public:
  Input<Buffer<uint16_t, 3>> original{ "original" };
  Input<Buffer<float, 3>> restored{ "restored" };
  Input<float[4]> black{ "black" };
  Input<float> white{ "white" };
  Output<Buffer<uint16_t, 3>> output{ "output" };
  Var x, y, c;
  void
  generate ()
  {
    const Expr valid
        = x >= restored.dim (0).min () && x <= restored.dim (0).max ()
          && y >= restored.dim (1).min () && y <= restored.dim (1).max ();
    auto bounded = BoundaryConditions::repeat_edge (restored);
    const Expr site = (x & 1) + 2 * (y & 1);
    const Expr zero = mux (site, { black[0], black[1], black[2], black[3] });
    const Expr value = zero + bounded (x, y, c) * (white - zero);
    output (x, y, c) = select (
        valid, saturating_cast<uint16_t> (clamp (value, 0.f, white) + .5f),
        original (x, y, c));
  }
  void
  schedule ()
  {
    output.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Encode : public Generator<Encode>
{
public:
  Input<Buffer<float, 3>> image{ "image" };
  Input<float> scale{ "scale" };
  Input<bool> sam{ "sam" };
  Output<Buffer<float, 3>> tensor{ "tensor" };
  Var x, y, c;
  void
  generate ()
  {
    _rgba (image);
    auto fetch = [&] (Expr i, Expr j)
      {
        auto site = [&] (Expr p, int axis)
          {
            return image.dim (axis).min ()
                   + clamp (p, 0, image.dim (axis).extent () - 1);
          };
        return round (255.f
                      * dt::encode_srgb (clamp (
                          image (site (i, 0), site (j, 1), c), 0.f, 1.f)));
      };
    Expr value
        = _linear ((x + .5f) / scale - .5f, (y + .5f) / scale - .5f, fetch);
    Expr normalized = (value - mux (c, { 123.675f, 116.28f, 103.53f }))
                      / mux (c, { 58.395f, 57.12f, 57.375f });
    Expr padded = x >= cast<int> (image.dim (0).extent () * scale + .5f)
                  || y >= cast<int> (image.dim (1).extent () * scale + .5f);
    tensor (x, y, c) = select (padded, 0.f, sam, normalized, value / 255.f);
  }
  void
  schedule ()
  {
    tensor.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Decode : public Generator<Decode>
{
public:
  Input<Buffer<float, 2>> mask{ "mask" };
  Input<float> scale{ "scale" };
  Input<bool> sam{ "sam" };
  Output<Buffer<float, 3>> coverage{ "coverage" };
  Var x, y, c;
  void
  generate ()
  {
    auto fetch = [&] (Expr i, Expr j)
      {
        auto site = [&] (Expr p, int axis)
          {
            return clamp (
                p, 0,
                clamp (cast<int> (coverage.dim (axis).extent () * scale + .5f),
                       1, mask.dim (axis).extent ())
                    - 1);
          };
        return mask (site (i, 0), site (j, 1));
      };
    Expr value
        = _linear ((x - coverage.dim (0).min () + .5f) * scale - .5f,
                   (y - coverage.dim (1).min () + .5f) * scale - .5f, fetch);
    coverage (x, y, c)
        = select (sam, 1.f / (1.f + exp (-value)), clamp (value, 0.f, 1.f));
  }
  void
  schedule ()
  {
    coverage.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};
}
HALIDE_REGISTER_GENERATOR (Shadows, dt_ai_shadows)
HALIDE_REGISTER_GENERATOR (Pack, dt_ai_pack)
HALIDE_REGISTER_GENERATOR (Unpack, dt_ai_unpack)
HALIDE_REGISTER_GENERATOR (Recover, dt_ai_recover)
HALIDE_REGISTER_GENERATOR (BayerPack, dt_ai_bayer_pack)
HALIDE_REGISTER_GENERATOR (BayerUnpack, dt_ai_bayer_unpack)
HALIDE_REGISTER_GENERATOR (Encode, dt_ai_encode)
HALIDE_REGISTER_GENERATOR (Decode, dt_ai_decode)

HALIDE_REGISTER_GENERATOR (BayerCodes, dt_ai_bayer_codes)
