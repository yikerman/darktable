/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lens/calibration.h"
#include <algorithm>
#include <cmath>

namespace dt::ops
{
// piecewise linear calibration curves, extended by their endpoints
static float
_sample (std::span<const float> x, std::span<const float> y, float r)
{
  const auto hi = std::ranges::lower_bound (x, r) - x.begin ();
  if (!hi)
    return y.front ();
  if (std::size_t (hi) == x.size ())
    return y[x.size () - 1];
  return std::lerp (y[hi - 1], y[hi], (r - x[hi - 1]) / (x[hi] - x[hi - 1]));
}

pixel_point
radial_profile::map (pixel_point q, int channel) const
{
  const double dx = (q.x - center.x) / scale, dy = (q.y - center.y) / scale;
  const auto gain
      = _sample (radii, std::span (factors).subspan (channel * radii.size ()),
                 std::hypot (dx, dy) * inv_radius);
  return { center.x + dx * gain, center.y + dy * gain };
}

// current embedded algorithm, iop/lens.cc:2498-2820
radial_profile
embedded_profile (const lens_settings &p, const lens_correction &data,
                  pixel_rect bounds, pixel_point center, float inv_radius)
{
  const auto *sony = std::get_if<sony_lens> (&data);
  const auto *fuji = std::get_if<fuji_lens> (&data);
  const auto *dng = std::get_if<dng_lens> (&data);
  const auto *olympus = std::get_if<olympus_lens> (&data);
  const auto *panasonic = std::get_if<panasonic_lens> (&data);
  const bool warp = p.modify_flags & 4, tca = p.modify_flags & 1,
             vig = p.modify_flags & 2;
  const std::size_t n = sony ? sony->knots.size () : 16;
  radial_profile out{ {}, {}, {}, {}, p.scale_md, center, inv_radius };
  out.factors.resize (n * 3);
  std::vector<float> dist, red, blue;
  if (fuji)
    {
      // Fuji radii index the source. only the warp needs conversion to
      // destination radii, since vignetting precedes geometric correction
      const auto append = [&] (lens_knot k)
        {
          out.vig_radii.push_back (k.radius);
          out.vignette.push_back (
              vig ? 1 - p.cor_vig_ft * (1 - k.vignetting / 100) : 1);
          dist.push_back (1 + p.cor_dist_ft * k.distortion / 100);
          red.push_back (p.cor_ca_r_ft * k.red);
          blue.push_back (p.cor_ca_b_ft * k.blue);
        };
      if (fuji->knots.front ().radius > 0)
        append ({ 0, 0, 0, 0, 100 });
      for (auto k : fuji->knots)
        append (k);
    }
  for (std::size_t i = 0; i < n; ++i)
    {
      const float r = float (i) / (n - 1), r2 = r * r;
      float x = r, d = 1, a = 0, b = 0, v = 1;
      if (sony)
        {
          const auto &k = sony->knots[i];
          x = k.radius;
          if (warp)
            d += p.cor_dist_ft * k.distortion * 0x1p-14f;
          if (tca)
            {
              a = p.cor_ca_r_ft * k.red * 0x1p-21f;
              b = p.cor_ca_b_ft * k.blue * 0x1p-21f;
            }
          if (vig)
            v = std::exp2 (
                .5f - std::exp2 (p.cor_vig_ft * k.vignetting * 0x1p-13f - 1));
        }
      else if (fuji)
        {
          const auto m = _sample (out.vig_radii, dist, r);
          x = r / m;
          if (warp)
            d = m;
          if (tca)
            {
              a = _sample (out.vig_radii, red, r);
              b = _sample (out.vig_radii, blue, r);
            }
        }
      else if (olympus)
        {
          const auto &k = olympus->distortion;
          const float s = r2 * k[3] * k[3];
          if (warp)
            d += p.cor_dist_ft
                 * (k[3] * (1 + s * (k[0] + s * (k[1] + s * k[2]))) - 1);
          if (tca && i)
            {
              const auto &c = olympus->tca;
              const float u = d * d * r2;
              a = p.cor_ca_r_ft * (c[0] + u * (c[1] + u * c[2]));
              b = p.cor_ca_b_ft * (c[3] + u * (c[4] + u * c[5]));
            }
        }
      else if (panasonic && warp && i)
        {
          const auto &k = *panasonic;
          float rd = r;
          for (int j = 0; j < 2; ++j)
            {
              const float u = rd * rd;
              const float f = 1 + k.scale * u * (k.a + u * (k.b + u * k.c));
              rd = f > 1e-6f ? r / f : r;
            }
          d += p.cor_dist_ft * (rd / r - 1);
        }
      out.factors[i] = d * (1 + a);
      out.factors[i + n] = d;
      out.factors[i + 2 * n] = d * (1 + b);
      if (dng)
        {
          if ((warp || tca) && !dng->warp.empty ())
            for (int c = 0; c < 3; ++c)
              {
                const auto &k = dng->warp[dng->warp.size () == 1 ? 0 : c];
                out.factors[i + c * n]
                    = 1
                      + p.cor_dist_ft
                            * (k[0] + r2 * (k[1] + r2 * (k[2] + r2 * k[3]))
                               - 1);
              }
          if (vig && dng->vignette)
            {
              const auto &k = *dng->vignette;
              v = 1
                  / (1
                     + p.cor_vig_ft * r2
                           * (k[0]
                              + r2
                                    * (k[1]
                                       + r2
                                             * (k[2]
                                                + r2 * (k[3] + r2 * k[4])))));
            }
        }
      if (!std::isfinite (x) || (i && x <= out.radii.back ()))
        throw std::invalid_argument ("invalid embedded lens radii");
      out.radii.push_back (x);
      if (!fuji)
        {
          out.vig_radii.push_back (x);
          out.vignette.push_back (v);
        }
    }
  const float edge = .5f * std::min (bounds.width, bounds.height) * inv_radius;
  float zoom = 0;
  for (int c = 0; c < 3; ++c)
    for (int i = 0; i < 200; ++i)
      zoom = std::max (zoom, _sample (out.radii,
                                      std::span (out.factors).subspan (c * n),
                                      edge + (1 - edge) * i / 199));
  if (!(zoom > 0 && std::isfinite (zoom)))
    throw std::invalid_argument ("invalid embedded lens scale");
  for (auto &v : out.factors)
    v /= zoom;
  if (!std::ranges::all_of (out.factors, [] (float x)
                              { return x > 0 && std::isfinite (x); })
      || !std::ranges::all_of (out.vignette,
                               [] (float v) { return std::isfinite (v); }))
    throw std::invalid_argument ("invalid embedded lens profile");
  for (auto &r : out.radii)
    r *= zoom;
  if (std::ranges::any_of (out.vignette,
                           [] (float v) { return std::abs (v - 1) > 1e-7f; }))
    out.applied |= 2;
  for (std::size_t i = 0; i < n; ++i)
    {
      if (std::abs (out.factors[n + i] - out.factors[n]) > 1e-7f)
        out.applied |= 4;
      if (out.factors[i] != out.factors[i + n]
          || out.factors[i + 2 * n] != out.factors[i + n])
        out.applied |= 1;
    }
  out.applied &= p.modify_flags;
  return out;
}
}
