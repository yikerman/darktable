/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/calibration.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"

#include <algorithm>
#include <sstream>

using namespace dt;
using namespace dt::chart;
using cases::check;

namespace
{
calibration
_saved (const calibration &raw, std::size_t count)
{
  const auto result = fit (raw, count);
  std::stringstream file;
  write_csv (file, result);
  const auto saved = read_csv (file);
  check (saved == result && saved.patches.size () == count);
  return saved;
}
}

int
main ()
{
  // Y goes from (1/2)^3 to (3/4)^3. in the cube root region this
  // multiplies both chroma components by 3/2
  const calibration gray{ "studio",
                          "D50",
                          { { "gray", { 42, 0, 0 }, { 71, 0, 0 } } } };
  const auto tone = _saved (gray, 0);
  check (tone.tone == std::vector<float>{ 0, 0, .125f, .421875f, 1, 1 });
  const calibration color{ {},
                           {},
                           { { "test", { 42, 12, -22 }, { 71, 18, -33 } } } };
  cases::close (differences (color, &tone).front ().cie76, 0, .002);
  check (cases::refuses ([&] { fit (tone, 0); }));
  check (cases::refuses ([&] { fit (gray, max_anchors + 1); }));
  std::istringstream empty ("name;n\ndescription;d\npatch;L_source;a_source;b_"
                            "source;L_reference;a_reference;b_reference\n");
  check (cases::refuses ([&] { read_csv (empty); }));

  // channel gains through the origin with one patch, and an
  // independent slope and intercept per channel with two
  const calibration raw{ "studio",
                         "D50",
                         { { "a", { 20, 10, -6 }, { 30, -10, 3 } },
                           { "b", { 60, -10, 14 }, { 50, 0, 13 } } } };
  const calibration single{ "studio", "D50", { raw.patches.front () } };
  const auto one = _saved (single, 1), two = _saved (raw, 2);
  check (fit (single, 2) == one);
  const calibration gain{ {},
                          {},
                          { { "probe", { 40, -2, 12 }, { 60, 2, -6 } } } };
  const calibration affine{ {},
                            {},
                            { { "probe", { 40, -2, 12 }, { 40, -4, 12 } } } };
  cases::close (differences (gain, &one).front ().cie76, 0, .002);
  cases::close (differences (affine, &two).front ().cie76, 0, .002);
  check (one.tone == two.tone && two.tone == fit (raw, 3).tone);

  auto combined = gray;
  combined.patches.push_back ({ "color", { 42, 12, -22 }, { 71, 15, -27 } });
  const auto both = _saved (combined, 2);
  check (both.tone == tone.tone);
  for (const auto &d : differences (combined, &both))
    cases::close (d.cie76, 0, .002);

  // after projecting out L*, b* and a*, skin and orange score 1.161
  // and .084 in succession. omitting either highlight selects blue first
  calibration chart{ {},
                     {},
                     { { "blue", { 36, 15, -52 }, { 38, 11, -54 } },
                       { "orange", { 58, 28, 57 }, { 62, 36, 57 } },
                       { "skin", { 65, 14, 15 }, { 64, 18, 17 } } } };
  const auto pair = _saved (chart, 2);
  check (pair.patches[0].name == "skin" && pair.patches[1].name == "orange");
  check (_saved (chart, 1).patches[0] == pair.patches[0]);
  std::ranges::reverse (chart.patches);
  check (fit (chart, 2) == pair);

  auto duplicate = raw;
  duplicate.patches.push_back (
      { "copy", raw.patches[0].source, raw.patches[0].reference });
  check (fit (duplicate, 2) == two);
  duplicate.patches.back ().reference[0] += 1;
  check (cases::refuses ([&] { fit (duplicate, 2); }));
}
