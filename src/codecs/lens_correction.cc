/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/lens_correction.h"
#include <algorithm>
#include <cmath>
#include <exiv2/exiv2.hpp>

namespace dt
{
void
read_lens_correction (const Exiv2::ExifData &tags, lens_correction &result)
{
  const auto find = [&] (const char *name) -> const Exiv2::Exifdatum *
    {
      const auto it = tags.findKey (Exiv2::ExifKey (name));
      return it != tags.end () && it->count () ? &*it : nullptr;
    };
  const auto valid
      = [] (float x) { return std::isfinite (x) && std::abs (x) <= 1e6f; };
  // common/exif.cc:1723-1945, including the numeric tags copied to DNG
  const auto *p = find ("Exif.PanasonicRaw.0x0119");
  if (!p)
    p = find ("Exif.Image.0xf119");
  if (p && p->size () == 32)
    {
      std::array<Exiv2::byte, 32> bytes{};
      p->copy (bytes.data (), Exiv2::littleEndian);
      const auto term = [&] (int i)
        {
          return Exiv2::getShort (bytes.data () + 2 * i, Exiv2::littleEndian)
                 / 32768.f;
        };
      if ((bytes[14] & 15) == 1 && term (5) > -1)
        {
          result = panasonic_lens{ term (8), term (4), term (11),
                                   1 / (1 + term (5)) };
          return;
        }
    }
  olympus_lens olympus;
  const auto copy = [&] (const char *key, auto &out)
    {
      if (const auto *v = find (key); v && v->count () == out.size ())
        for (std::size_t i = 0; i < out.size (); ++i)
          out[i] = v->toFloat (i);
    };
  copy ("Exif.OlympusIp.0x150a", olympus.distortion);
  copy ("Exif.OlympusIp.0x150c", olympus.tca);
  if (std::ranges::all_of (olympus.distortion, valid)
      && std::ranges::all_of (olympus.tca, valid))
    {
      auto &d = olympus.distortion;
      if (!d[0] && !d[1] && !d[2])
        d[3] = 1;
      if (olympus != olympus_lens{})
        {
          result = olympus;
          return;
        }
    }
  auto d = find ("Exif.Fujifilm.GeometricDistortionParams");
  auto ca = find ("Exif.Fujifilm.ChromaticAberrationParams");
  auto v = find ("Exif.Fujifilm.VignettingParams");
  if (d && ca && v && d->count () == v->count ())
    {
      const bool older = d->count () == 23 && ca->count () == 31;
      if (!older && !(d->count () == 19 && ca->count () == 29))
        return;
      const int n = older ? 11 : 9;
      const auto *mode = find ("Exif.Fujifilm.CropMode");
      const float crop
          = mode && (mode->toInt64 () == 2 || mode->toInt64 () == 4) ? 1.25f
                                                                     : 1.f;
      fuji_lens lens;
      for (int i = 0; i < n; ++i)
        {
          const bool missing = older && i == 0;
          const float x = d->toFloat (i + 1);
          const float red = missing ? 0 : ca->toFloat (i + 10);
          const float blue = missing ? 0 : ca->toFloat (i + (older ? 20 : 19));
          const float a = d->toFloat (i + n + 1), b = v->toFloat (i + n + 1);
          if (x != v->toFloat (i + 1)
              || x != (missing ? 0 : ca->toFloat (i + !older)) || !valid (x)
              || x < 0 || (i && crop * x <= lens.knots.back ().radius)
              || !valid (a) || !valid (b) || !valid (red) || !valid (blue))
            return;
          lens.knots.push_back ({ crop * x, a, red, blue, b });
        }
      result = std::move (lens);
      return;
    }
  d = find ("Exif.SubImage1.DistortionCorrParams");
  ca = find ("Exif.SubImage1.ChromaticAberrationCorrParams");
  v = find ("Exif.SubImage1.VignettingCorrParams");
  if (!d || !ca || !v)
    {
      d = find ("Exif.Image.0x7037");
      ca = find ("Exif.Image.0x7035");
      v = find ("Exif.Image.0x7032");
    }
  if (!d || !ca || !v)
    return;
  const auto n = d->toInt64 ();
  if (n < 2 || n > 16 || ca->toInt64 () != 2 * n || v->toInt64 () != n
      || d->count () <= std::size_t (n) || ca->count () <= std::size_t (2 * n)
      || v->count () <= std::size_t (n))
    return;
  sony_lens lens;
  for (int i = 1; i <= n; ++i)
    {
      const float a = d->toFloat (i), b = v->toFloat (i),
                  red = ca->toFloat (i), blue = ca->toFloat (i + n);
      if (!valid (a) || !valid (b) || !valid (red) || !valid (blue))
        return;
      lens.knots.push_back ({ (i - .5f) / (n - 1), a, red, blue, b });
    }
  result = std::move (lens);
}
}
