/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/tool.h"
#include "ops/crop/settings.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
check (bool valid, std::source_location at = std::source_location::current ())
{
  if (valid)
    return;
  std::fprintf (stderr, "failed at line %u\n", at.line ());
  std::exit (1);
}

static bool
_inside (pixel_rect input, pixel_rect r)
{
  return r.width > 0 && r.height > 0 && r.x >= input.x && r.y >= input.y
         && r.x + r.width <= input.x + input.width
         && r.y + r.height <= input.y + input.height;
}

static void
_drags ()
{
  constexpr pixel_rect input{ 0, 0, 6000, 4000 },
      start{ 1000, 1000, 3000, 2000 };
  constexpr proportion wide{ 3, 2 };

  check (move_crop (input, start, -250.4, 99.6)
         == pixel_rect{ 750, 1100, 3000, 2000 });
  check (move_crop (input, start, 1e9, -1e9)
         == pixel_rect{ 3000, 0, 3000, 2000 });

  // free edges: only the held ones move, and never past the opposite one
  check (resize_crop (input, start, { -1, 0 }, 200, 777, {})
         == pixel_rect{ 1200, 1000, 2800, 2000 });
  check (resize_crop (input, start, { 1, 1 }, -100, 50, {})
         == pixel_rect{ 1000, 1000, 2900, 2050 });
  check (resize_crop (input, start, { -1, -1 }, 1e9, -1e9, {})
         == pixel_rect{ 3999, 0, 1, 3000 });
  check (resize_crop (input, start, { 1, 0 }, -1e9, 0, {})
         == pixel_rect{ 1000, 1000, 1, 2000 });

  // with a ratio the opposite corner stays, or the center along a single edge
  check (resize_crop (input, start, { 1, 1 }, 600, 0, wide)
         == pixel_rect{ 1000, 1000, 3300, 2200 });
  check (resize_crop (input, start, { -1, -1 }, -600, -400, wide)
         == pixel_rect{ 400, 600, 3600, 2400 });
  check (resize_crop (input, start, { 1, 0 }, 600, 0, wide)
         == pixel_rect{ 1000, 800, 3600, 2400 });
  check (resize_crop (input, start, { 0, -1 }, 0, 400, wide)
         == pixel_rect{ 1300, 1400, 2400, 1600 });
  // the right edge follows the pointer until the crop fills the height
  check (resize_crop (input, start, { 1, 0 }, 1800, 0, wide)
         == pixel_rect{ 1000, 400, 4800, 3200 });
  check (resize_crop (input, start, { 1, 1 }, 1e9, 1e9, wide)
         == pixel_rect{ 1000, 1000, 4500, 3000 });

  // shift: the center stays and any proportion is kept
  check (scale_crop (input, { 1000, 1000, 2000, 1000 }, { 1, 0 }, 100, 0, {})
         == pixel_rect{ 900, 950, 2200, 1100 });
  check (
      scale_crop (input, { 1000, 1000, 2000, 1000 }, { -1, -1 }, 100, 50, {})
      == pixel_rect{ 1100, 1050, 1800, 900 });

  // all results are crops of the input with the exact ratio, wherever the
  // pointer goes
  constexpr pixel_rect odd{ 5, -3, 1013, 677 };
  for (const auto ratio :
       { proportion{ 3, 2 }, { 2, 3 }, { 1, 1 }, { 16, 9 }, { 8, 5 } })
    {
      const auto area = fit_crop (odd, odd, ratio);
      for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
          for (double dx = -1500; dx <= 1500; dx += 97.3)
            for (double dy = -1500; dy <= 1500; dy += 131.9)
              {
                check (_inside (odd, move_crop (odd, area, dx, dy)));
                const auto r
                    = resize_crop (odd, area, { x, y }, dx, dy, ratio);
                check (_inside (odd, r)
                       && r.width * ratio.height == r.height * ratio.width);
                check (_inside (
                    odd, scale_crop (odd, area, { x, y }, dx, dy, ratio)));
                check (_inside (
                    odd, resize_crop (odd, area, { x, y }, dx, dy, {})));
                if (x < 0 && y)
                  check (r.x + r.width == area.x + area.width);
                if (y > 0 && x)
                  check (r.y == area.y);
              }
    }
  // a frame smaller than one step of the ratio, and a ratio without small
  // steps
  check (_inside ({ 0, 0, 3, 2 }, fit_crop ({ 0, 0, 3, 2 }, { 0, 0, 3, 2 },
                                            proportion{ 16, 9 })));
  const auto golden
      = fit_crop (input, input, proportion{ 16180340, 10000000 });
  check (golden.width == 6000 && golden.height == 3708);
}

static void
_aspects ()
{
  constexpr pixel_rect wide{ 0, 0, 6000, 4000 }, tall{ 0, 0, 4000, 6000 };
  // trying other proportions and coming back restores the crop
  constexpr pixel_rect start{ 1200, 700, 3000, 2000 };
  const auto square = fit_crop (wide, start, proportion{ 1, 1 });
  check (square == pixel_rect{ 1700, 700, 2000, 2000 }
         && fit_crop (wide, square, proportion{ 3, 2 }) == start);
  check (fit_crop (wide, start, {}) == start);

  crop_settings crop;
  crop = choose_aspect (crop, crop_aspect::fixed, { 3, 2 }, wide, wide);
  check (crop.ratio == proportion{ 3, 2 } && crop.area (wide) == wide);
  crop = turn_aspect (crop, wide, wide);
  check (crop.ratio == proportion{ 2, 3 }
         && crop.area (wide) == pixel_rect{ 3334, 0, 2666, 3999 });
  crop = turn_aspect (crop, wide, wide);
  check (crop.ratio == proportion{ 3, 2 }
         && crop.area (wide) == pixel_rect{ 1668, 1111, 4332, 2888 });
  crop = choose_aspect ({}, crop_aspect::fixed, { 32, 20 }, tall, tall);
  check (crop.ratio == proportion{ 5, 8 }
         && crop.area (tall) == pixel_rect{ 125, 0, 3750, 6000 });

  // the original proportion belongs to the photograph, also after its frame
  // has turned
  constexpr pixel_rect original{ 0, 0, 6016, 4016 },
      leaning{ 0, 0, 4100, 6100 };
  crop = choose_aspect ({}, crop_aspect::original, {}, original, original);
  check (crop.aspect == crop_aspect::original
         && crop.area (original) == original);
  check (*crop_ratio (crop, wide) == proportion{ 6000, 4000 });
  crop = choose_aspect ({}, crop_aspect::original, {}, leaning, original);
  const auto area = crop.area (leaning);
  check (crop.aspect == crop_aspect::original_turned
         && std::abs (double (area.height) / area.width - 6016. / 4016)
                < 1e-3);
  check (turn_aspect (crop, leaning, original).aspect
         == crop_aspect::original);
  crop = choose_aspect (crop, crop_aspect::free, {}, leaning, original);
  check (crop.area (leaning) == area && !crop_ratio (crop, original)
         && turn_aspect (crop, leaning, original) == crop);
}

static void
_transpose ()
{
  constexpr pixel_rect wide{ 0, 0, 1536, 768 }, tall{ 0, 0, 768, 1536 };
  const auto turn = [] (pixel_rect input, pixel_rect box)
    {
      crop_settings crop{ .aspect = crop_aspect::fixed,
                          .ratio = { box.width, box.height } };
      crop.set_area (input, box);
      return turn_aspect (crop, input, input).area (input);
    };
  // a 288 x 144 box grows to 288 x 576 about the old midline
  check (turn (wide, { 768, 312, 288, 144 })
         == pixel_rect{ 768, 96, 288, 576 });
  check (turn (tall, { 312, 768, 144, 288 })
         == pixel_rect{ 96, 768, 576, 288 });
  // at either end only 360 of the 576 samples fit. keep the right or bottom
  // edge
  for (const int start : { 0, 624 })
    {
      const int edge = start ? 408 : 0;
      check (turn (wide, { 768, start, 288, 144 })
             == pixel_rect{ 876, edge, 180, 360 });
      check (turn (tall, { start, 768, 144, 288 })
             == pixel_rect{ edge, 876, 360, 180 });
    }
  constexpr pixel_rect tiny{ -8, 17, 5, 1 };
  check (turn (tiny, tiny) == pixel_rect{ -4, 17, 1, 1 });
  constexpr pixel_rect odd{ -8, 17, 559, 357 };
  for (const auto ratio :
       { proportion{ 5, 3 }, { 3, 5 }, { 16, 9 }, { 9, 16 } })
    {
      const auto before = fit_crop (odd, odd, ratio);
      const auto after = turn (odd, before);
      check (_inside (odd, after)
             && after.width * ratio.width == after.height * ratio.height);
    }
}

static void
_entry ()
{
  const auto parsed = [] (const char *text)
    { return parse_proportion (text).value_or (proportion{ 0, 0 }); };
  check (parsed ("3:2") == proportion{ 3, 2 }
         && parsed (" 16/10 ") == proportion{ 8, 5 });
  check (parsed ("2.39:1") == proportion{ 239, 100 }
         && parsed ("1,85") == proportion{ 37, 20 });
  check (parsed ("2") == proportion{ 2, 1 }
         && parsed ("14142136:10000000") == proportion{ 1767767, 1250000 });
  for (const auto *bad : { "", ":", "3:", ":2", "0:1", "1:0", "-3:2", "3:2:1",
                           "1.2.3", "a", "3x2", "99999999999", "." })
    check (!parse_proportion (bad));
}

static void
_handles ()
{
  const auto at = [] (double x, double y)
    { return crop_handle_at ({ x, y }, 300, 200, 30, false).value (); };
  check (at (0, 100) == crop_handle{ -1, 0 }
         && at (299, 199) == crop_handle{ 1, 1 }
         && at (150, 10) == crop_handle{ 0, -1 }
         && at (150, 100) == crop_handle{} && at (31, 169) == crop_handle{});
  check (!crop_handle_at ({ -1, 5 }, 300, 200, 30, false)
         && !crop_handle_at ({ 5, 201 }, 300, 200, 30, false));
  // a tiny crop keeps a middle to move it by
  check (*crop_handle_at ({ 10, 10 }, 20, 20, 30, false) == crop_handle{});
  check (*crop_handle_at ({ 100, 90 }, 300, 200, 30, true)
         == crop_handle{ -1, 0 });
}

int
main ()
{
  _drags ();
  _aspects ();
  _transpose ();
  _entry ();
  _handles ();
}
