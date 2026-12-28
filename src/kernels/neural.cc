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

class LinearBoost : public Generator<LinearBoost>
{
public:
  Input<Buffer<float, 3>> image{ "image" };
  Input<float> goal{ "goal" };
  Output<Buffer<float, 1>> boost{ "boost" };
  void
  generate ()
  {
    _rgba (image);
    Var i;
    Expr w = image.dim (0).extent (), h = image.dim (1).extent ();
    RDom p (image.dim (0).min (), w, image.dim (1).min (), h, 0, 3);
    Expr mean = cast<float> (sum (cast<double> (image (p.x, p.y, p.z)))
                             / (w * h * 3));
    boost (i) = select (mean > 1e-4f, clamp (goal / mean, 1.f, 100.f), 1.f);
  }
};

class LinearPack : public Generator<LinearPack>
{
public:
  Input<Buffer<float, 3>> image{ "image" };
  Input<int> left{ "left" }, top{ "top" };
  Input<float> boost{ "boost" };
  Output<Buffer<float, 3>> tensor{ "tensor" };
  Var x, y, c;
  void
  generate ()
  {
    _rgba (image);
    const Expr u
        = image.dim (0).min () + _mirror (x + left, image.dim (0).extent ());
    const Expr v
        = image.dim (1).min () + _mirror (y + top, image.dim (1).extent ());
    tensor (x, y, c) = image (u, v, c) * boost;
  }
  void
  schedule ()
  {
    tensor.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

// neighboring ramps sum to one, including at the four-way seam
Expr
_weight (Expr index, Expr start, Expr size, Expr extent, Expr overlap)
{
  Expr d = index - start;
  Expr span = 2.f * overlap;
  return select (start > 0 && d < 2 * overlap, (d + .5f) / span,
                 start + size - overlap < extent && d >= size - 2 * overlap,
                 (size - d - .5f) / span, 1.f);
}

class LinearUnpack : public Generator<LinearUnpack>
{
public:
  Input<Buffer<float, 3>> image{ "image" }, packed{ "packed" },
      prediction{ "prediction" }, prior{ "prior" };
  Input<int> left{ "left" }, top{ "top" }, overlap{ "overlap" };
  Input<float> boost{ "boost" }, strength{ "strength" };
  Input<bool> match{ "match" };
  Output<Buffer<float, 3>> result{ "result" };
  Var x, y, c;
  Func gain;
  void
  generate ()
  {
    _rgba (image);
    _rgba (prior);
    _rgba (result);
    Expr size = packed.dim (0).extent ();
    RDom r (0, size, 0, size, 0, 3);
    Expr a = sum (cast<double> (packed (r.x, r.y, r.z)));
    Expr b = sum (cast<double> (prediction (r.x, r.y, r.z)));
    gain () = select (match && abs (b) > 1e-8f * (size * size * 3),
                      cast<float> (a / b), 1.f)
              / boost;
    Expr u = x - image.dim (0).min (), v = y - image.dim (1).min ();
    Expr weight = _weight (u, left, size, image.dim (0).extent (), overlap)
                  * _weight (v, top, size, image.dim (1).extent (), overlap);
    Expr corrected = prediction (u - left, v - top, min (c, 2)) * gain ();
    result (x, y, c)
        = select (c == 3, image (x, y, c),
                  prior (x, y, c)
                      + weight * lerp (image (x, y, c), corrected, strength));
  }
  void
  schedule ()
  {
    gain.compute_root ();
    result.bound (c, 0, 4)
        .reorder (c, x, y)
        .unroll (c)
        .parallel (y)
        .vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class BayerPack : public Generator<BayerPack>
{
public:
  Input<Buffer<float, 3>> raw{ "raw" };
  Input<int> left{ "left" }, top{ "top" };
  Input<uint32_t> filters{ "filters" };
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
    Expr u = site (2 * x + left + (c & 1), 0);
    Expr v = site (2 * y + top + (c >> 1), 1);
    tensor (x, y, c)
        = raw (u, v, 0)
          * mux (dt::bayer_color (u, v, filters), { wb[0], wb[1], wb[2] });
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
  Input<Buffer<float, 3>> raw{ "raw" }, packed{ "packed" }, rgb{ "rgb" },
      prior{ "prior" };
  Input<int> overlap{ "overlap" };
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
    Expr greens = dt::bayer_color (raw.dim (0).min () + left,
                                   raw.dim (1).min () + top, filters)
                  == 1;
    Expr diagonal = packed (p.x, p.y, 0) + packed (p.x, p.y, 3);
    Expr other = packed (p.x, p.y, 1) + packed (p.x, p.y, 2);
    Expr a = sum (cast<double> (select (greens, .5f * diagonal + other,
                                        diagonal + .5f * other)))
             * 4;
    Expr b = sum (cast<double> (rgb (r.x, r.y, r.z)));
    gain () = select (match && abs (b) > 1.e-6f * abs (a), cast<float> (a / b),
                      1.f);
    const Expr ch = dt::bayer_color (x, y, filters);
    const Expr v = rgb (x - raw.dim (0).min () - left,
                        y - raw.dim (1).min () - top, clamp (ch, 0, 2))
                   * gain () / mux (ch, { wb[0], wb[1], wb[2] });
    Expr size = rgb.dim (0).extent ();
    Expr weight = _weight (x - raw.dim (0).min (), left, size,
                           raw.dim (0).extent (), overlap)
                  * _weight (y - raw.dim (1).min (), top, size,
                             raw.dim (1).extent (), overlap);
    result (x, y, c)
        = prior (x, y, c) + weight * lerp (raw (x, y, c), v, strength);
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

// average the camera JPEG codes in the source boxes (imageio_dng.c:210-234)
class Thumbnail : public Generator<Thumbnail>
{
public:
  Input<Buffer<uint8_t, 3>> image{ "image" };
  Output<Buffer<uint8_t, 3>> thumbnail{ "thumbnail" };
  Var x, y, c;
  void
  generate ()
  {
    image.dim (0).set_stride (3);
    image.dim (2).set_bounds (0, 3).set_stride (1);
    thumbnail.dim (0).set_stride (3);
    thumbnail.dim (2).set_bounds (0, 3).set_stride (1);
    Expr w = image.dim (0).extent (), h = image.dim (1).extent ();
    Expr tw = thumbnail.dim (0).extent (), th = thumbnail.dim (1).extent ();
    Expr x0 = x * w / tw, y0 = y * h / th, dx = (x + 1) * w / tw - x0,
         dy = (y + 1) * h / th - y0;
    RDom r (0, (w + tw - 1) / tw, 0, (h + th - 1) / th);
    Expr value
        = image (clamp (x0 + r.x, 0, w - 1), clamp (y0 + r.y, 0, h - 1), c);
    Expr code = cast<uint32_t> (value);
    Expr total = sum (select (r.x < dx && r.y < dy, code, cast<uint32_t> (0)));
    thumbnail (x, y, c)
        = cast<uint8_t> (total / cast<uint32_t> (max (1, dx * dy)));
  }
  void
  schedule ()
  {
    thumbnail.parallel (y);
  }
};

class Guide : public Generator<Guide>
{
public:
  Input<Buffer<float, 3>> image{ "image" };
  Output<Buffer<uint8_t, 3>> codes{ "codes" };
  void
  generate ()
  {
    Var x, y, c;
    _rgba (image);
    _rgba (codes);
    Expr v = clamp (image (x, y, c), 0.f, 1.f);
    codes (x, y, c)
        = saturating_cast<uint8_t> (round (255.f * dt::encode_srgb (v)));
    codes.reorder (c, x, y).unroll (c).parallel (y);
  }
};

class Encode : public Generator<Encode>
{
public:
  Input<Buffer<uint8_t, 3>> image{ "image" };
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
        return cast<float> (image (site (i, 0), site (j, 1), c));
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
  Input<Buffer<uint8_t, 3>> guide{ "guide" };
  Input<float> scale{ "scale" };
  Input<bool> sam{ "sam" };
  Output<Buffer<float, 3>> coverage{ "coverage" };
  void
  generate ()
  {
    Var x, y, c;
    _rgba (guide);
    Func luma;
    const auto channel = [&] (int k) { return cast<int> (guide (x, y, k)); };
    luma (x, y)
        = (54 * channel (0) + 183 * channel (1) + 19 * channel (2)) >> 8;
    auto sample = [&] (Expr pixel, int axis)
      { return (pixel - guide.dim (axis).min () + .5f) * scale - .5f; };
    const Expr u = sample (x, 0), v = sample (y, 1);
    const Expr left = floor (u), top = floor (v);
    auto corner = [&] (Expr p, int axis)
      {
        Expr n = cast<int> (guide.dim (axis).extent () * scale + .5f);
        return clamp (cast<int> (p), 0,
                      clamp (n, 1, mask.dim (axis).extent ()) - 1);
      };
    auto inverse = [&] (Expr p, int axis)
      {
        return guide.dim (axis).min ()
               + clamp (cast<int> ((p + .5f) / scale), 0,
                        guide.dim (axis).extent () - 1);
      };
    // map each source corner back to the guide for the range weight
    Expr total = 0.f, mass = 0.f, linear = 0.f;
    for (int j = 0; j < 2; ++j)
      for (int i = 0; i < 2; ++i)
        {
          const Expr sx = corner (left + i, 0), sy = corner (top + j, 1);
          const Expr d
              = (luma (x, y) - luma (inverse (sx, 0), inverse (sy, 1)))
                / 25.5f;
          const Expr spatial = (i ? u - left : 1.f - (u - left))
                               * (j ? v - top : 1.f - (v - top));
          const Expr weight = spatial * exp (-.5f * d * d);
          linear += spatial * mask (sx, sy);
          total += weight * mask (sx, sy);
          mass += weight;
        }
    const Expr value = select (mass > 1.e-6f, total / mass, linear);
    coverage (x, y, c)
        = select (sam, 1.f / (1.f + exp (-value)), clamp (value, 0.f, 1.f));
    luma.compute_root ().parallel (y).vectorize (x, 8,
                                                 TailStrategy::GuardWithIf);
    coverage.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Classify : public Generator<Classify>
{
public:
  Input<Buffer<float, 3>> mask{ "mask" };
  Input<Buffer<float, 3>> before{ "before" };
  Input<float> threshold{ "threshold" };
  Output<Buffer<int32_t, 2>> labels{ "labels" };
  Output<Buffer<int32_t, 1>> summary{ "summary" };
  void
  generate ()
  {
    Var x, y;
    const Expr p = mask (x + mask.dim (0).min (), y + mask.dim (1).min (), 0);
    // a tie is interior for the distance transform but not a component seed
    labels (x, y)
        = select (p > threshold, 3, p == threshold, 2, p > .05f, 1, 0);
    const Expr w = mask.dim (0).extent (), h = mask.dim (1).extent ();
    RDom r (0, w, 0, h);
    const Expr a = labels (r.x, r.y) == 3;
    const Expr b
        = before (r.x + mask.dim (0).min (), r.y + mask.dim (1).min (), 0)
          > threshold;
    Func stats;
    stats () = Tuple (w, h, -1, -1, 0, 0);
    stats () = Tuple (min (stats ()[0], select (a, r.x, w)),
                      min (stats ()[1], select (a, r.y, h)),
                      max (stats ()[2], select (a, r.x, -1)),
                      max (stats ()[3], select (a, r.y, -1)),
                      stats ()[4] + cast<int> (a && b),
                      stats ()[5] + cast<int> (a || b));
    Var k;
    summary (k) = mux (k, { stats ()[0], stats ()[1], stats ()[2], stats ()[3],
                            stats ()[4], stats ()[5] });
    stats.compute_root ();
    labels.compute_root ().parallel (y).vectorize (x, 8,
                                                   TailStrategy::GuardWithIf);
    summary.bound (k, 0, 6).unroll (k);
  }
};

class Keep : public Generator<Keep>
{
public:
  Input<Buffer<float, 3>> mask{ "mask" };
  Input<Buffer<int32_t, 2>> labels{ "labels" };
  Input<Buffer<uint8_t, 1>> keep{ "keep" };
  Output<Buffer<float, 3>> coverage{ "coverage" };
  void
  generate ()
  {
    Var x, y, c;
    const Expr id = labels (x - mask.dim (0).min (), y - mask.dim (1).min ());
    coverage (x, y, c) = select (
        keep (clamp (id, 0, keep.dim (0).max ())) != 0, mask (x, y, c), 0.f);
    coverage.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Native : public Generator<Native>
{
public:
  Input<Buffer<float, 3>> coverage{ "coverage" };
  Output<Buffer<float, 3>> output{ "output" };
  void
  generate ()
  {
    Var x, y, c;
    const auto src = BoundaryConditions::repeat_edge (coverage);
    auto coordinate = [&] (Expr v, int axis)
      {
        return (v - output.dim (axis).min () + .5f)
                   * coverage.dim (axis).extent ()
                   / output.dim (axis).extent ()
               - .5f + coverage.dim (axis).min ();
      };
    output (x, y, c)
        = clamp (_linear (coordinate (x, 0), coordinate (y, 1),
                          [&] (Expr i, Expr j) { return src (i, j, c); }),
                 0.f, 1.f);
    output.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};
}
HALIDE_REGISTER_GENERATOR (Shadows, dt_ai_shadows)
HALIDE_REGISTER_GENERATOR (Pack, dt_ai_pack)
HALIDE_REGISTER_GENERATOR (Unpack, dt_ai_unpack)
HALIDE_REGISTER_GENERATOR (Recover, dt_ai_recover)
HALIDE_REGISTER_GENERATOR (LinearBoost, dt_ai_linear_boost)
HALIDE_REGISTER_GENERATOR (LinearPack, dt_ai_linear_pack)
HALIDE_REGISTER_GENERATOR (LinearUnpack, dt_ai_linear_unpack)
HALIDE_REGISTER_GENERATOR (BayerPack, dt_ai_bayer_pack)
HALIDE_REGISTER_GENERATOR (BayerUnpack, dt_ai_bayer_unpack)
HALIDE_REGISTER_GENERATOR (Thumbnail, dt_ai_thumbnail)
HALIDE_REGISTER_GENERATOR (Guide, dt_ai_guide)
HALIDE_REGISTER_GENERATOR (Classify, dt_ai_classify)
HALIDE_REGISTER_GENERATOR (Keep, dt_ai_keep)
HALIDE_REGISTER_GENERATOR (Native, dt_ai_native)
HALIDE_REGISTER_GENERATOR (Encode, dt_ai_encode)
HALIDE_REGISTER_GENERATOR (Decode, dt_ai_decode)

HALIDE_REGISTER_GENERATOR (BayerCodes, dt_ai_bayer_codes)
