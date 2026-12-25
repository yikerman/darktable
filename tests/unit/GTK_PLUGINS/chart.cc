/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/layout.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <lcms2.h>
#include <sstream>

using namespace dt;
using namespace dt::chart;

static bool
_near (float x, float y)
{
  return std::abs (x - y) < .002f;
}

static bool
_rejects (auto run)
{
  try
    {
      run ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  cases::profile paths;
  std::istringstream description (
      "BOXES 5\n F _ _ 0 0 20 0 20 20 0 20\n"
      " Y 1 2 A B 10 10 0 0 10 10\n D _ _ Z Z 1 1 0 0 0 0\n\nBOX_SHRINK 1\n\n"
      "EXPECTED XYZ 2\n A1 0 0 0\n B2 96.42 100 82.49\n");
  const auto grid = read_cht (description);
  if (grid.cells.size () != 4 || grid.marks.size () != 2
      || grid.cells[1].name != "A2" || grid.cells[2].name != "B1"
      || !_near (grid.cells[3].expected.value ()[0], 100))
    return 1;
  std::istringstream bad ("BOXES 1\n X 5 1 A A 1 1 0 0 1 1\n");
  if (!_rejects ([&] { read_cht (bad); }))
    return 2;
  const auto q = sample_box (grid.cells[0], grid.margin, 1);
  if (!_near (q[0].x, .05f) || !_near (q[2].y, .45f)
      || !_rejects ([&] { sample_box (grid.cells[0], grid.margin, 6); }))
    return 3;
  const quad corners{ { { .05, .1 }, { .6, .2 }, { .92, .88 }, { .11, .7 } } };
  const auto mapped = project (corners, unit);
  for (int j = 0; j < 4; ++j)
    if (!_near (mapped[j].x, corners[j].x)
        || !_near (mapped[j].y, corners[j].y))
      return 4;
  auto crossed = corners;
  std::swap (crossed[0], crossed[1]);
  if (!_rejects ([&] { project (crossed, unit); }))
    return 5;

  const auto it8 = paths.home / "sample.it8";
  std::ofstream (it8)
      << "CGATS.17\nNUMBER_OF_FIELDS 4\nBEGIN_DATA_FORMAT\n"
         "SAMPLE_ID LAB_L LAB_A LAB_B\nEND_DATA_FORMAT\nNUMBER_OF_SETS "
         "4\nBEGIN_DATA\n"
         "A1 0 0 0\nA2 25 -17 43\nB1 77 1 -1\nB2 100 0 0\nEND_DATA\n";
  auto values = read_it8 (it8, grid);
  if (values.size () != 4 || values[1] != lab{ 25, -17, 43 })
    return 6;

  auto rgb = image_buffer::allocate (
      { 5, 14, 16, 16 }, { color_model::rgb, channel_role::alpha });
  for (int y = 14; y < 30; ++y)
    for (int x = 5; x < 21; ++x)
      for (int c = 0; c < 4; ++c)
        rgb (x, y, c) = c == 3 || (y >= 22 && x >= 13) ? 1.f
                        : y < 22                       ? 0.f
                                                       : .5f;
  const auto linear = sample (grid, rgb, unit, 1);
  if (!_near (linear[0][0], 0) || !_near (linear[2][0], 76.06926f)
      || !_near (linear[3][0], 100))
    return 7;
  const auto rotated
      = sample (grid, rgb, { { { 1, 0 }, { 1, 1 }, { 0, 1 }, { 0, 0 } } }, 1);
  if (!_near (rotated[1][0], 100) || !_near (rotated[3][0], 76.06926f))
    return 8;

  const auto pfm = paths.home / "sample.pfm";
  {
    std::ofstream stream (pfm, std::ios::binary);
    stream << "PF\n2 2\n-1.0\n";
    for (int i : { 2, 3, 0, 1 })
      stream.write (reinterpret_cast<const char *> (values[i].data ()),
                    3 * sizeof (float));
  }
  auto measured = sample (grid, open_image (pfm, true), unit, 0);
  for (int i = 0; i < 4; ++i)
    for (int c = 0; c < 3; ++c)
      if (!_near (measured[i][c], values[i][c]))
        return 9;

  calibration raw{ "studio",
                   "daylight; D50",
                   { { "neutral1", { 25, 0, 0 }, { 18, 0, 0 } },
                     { "neutral2", { 70, 0, 0 }, { 82, 0, 0 } },
                     { "blue", { 47, 20, -43 }, { 52, 17, -47 } },
                     { "orange", { 69, 46, 68 }, { 72, 40, 61 } },
                     { "green", { 56, -32, 15 }, { 58, -33, 12 } },
                     { "skin", { 71, 22, 16 }, { 78, 27, 19 } } } };
  auto correction = fit (raw, 10);
  if (correction.tone.size () != 8 || correction.patches.size () != 8
      || fit (raw, 5).patches.size () != 5)
    return 10;
  for (const auto &v : { raw, correction })
    {
      std::stringstream csv;
      write_csv (csv, v);
      if (read_csv (csv) != v)
        return 11;
    }
  std::istringstream invalid ("name;n\ndescription;d\npatch;L_source;a_source;"
                              "b_source;L_reference;a_reference;b_reference\n"
                              "patch1;4;5;6;7;NaN;9\n");
  if (!_rejects ([&] { read_csv (invalid); })
      || !_rejects ([&] { fit (correction, 9); }))
    return 12;
  const auto before = differences (raw),
             after = differences (raw, &correction);
  for (std::size_t i = 0; i < raw.patches.size (); ++i)
    {
      auto [id, a, b] = raw.patches[i];
      const cmsCIELab src{ a[0], a[1], a[2] }, dst{ b[0], b[1], b[2] };
      if (!_near (before[i].cie2000, cmsCIE2000DeltaE (&src, &dst, 1, 1, 1))
          || !_near (before[i].cie76, cmsDeltaE (&src, &dst))
          || !_near (after[i].cie76, 0))
        return 13;
    }
  // the curve multiplies all light of a color by what a gray of its luminance
  // gets
  const calibration doubled{ "tone",
                             {},
                             { { "white", { 100, 0, 0 }, { 100, 0, 0 } } },
                             { 0, 0, .25f, .5f, 1, 1 } };
  const auto light = [] (double l, double a, double b, double factor)
    {
      const cmsCIELab in{ l, a, b };
      cmsCIEXYZ xyz;
      cmsLab2XYZ (nullptr, &xyz, &in);
      xyz = { xyz.X * factor, xyz.Y * factor, xyz.Z * factor };
      cmsCIELab out;
      cmsXYZ2Lab (nullptr, &out, &xyz);
      return lab{ float (out.L), float (out.a), float (out.b) };
    };
  for (const lab &color :
       { lab{ 50, 0, 0 }, { 45, 20, -30 }, { 30, -12, 25 } })
    if (const calibration probe{
            "probe",
            {},
            { { "probe", color, light (color[0], color[1], color[2], 2) } } };
        !_near (differences (probe, &doubled)[0].cie76, 0))
      return 19;
  const auto one = checker_table (std::span (raw.patches).first (1));
  if (one.size () != 18
      || std::ranges::any_of (one,
                              [] (float v) { return !std::isfinite (v); }))
    return 14;
  raw.patches.push_back ({ "another", { 25, 0, 0 }, { 22, 0, 0 } });
  if (!_rejects ([&] { fit (raw, 10); })
      || !_rejects ([&] { checker_table (raw.patches); }))
    return 15;

  const auto maps = [] (std::vector<patch> anchors, lab sample, lab expected)
    {
      calibration checker{ "test", {}, std::move (anchors) };
      auto probes = checker;
      probes.patches.push_back ({ "probe", sample, expected });
      return std::ranges::all_of (differences (probes, &checker),
                                  [] (const difference &d)
                                    { return _near (d.cie76, 0); });
    };
  // with fewer than four anchors, the basis determines the result away from
  // them
  if (!maps ({ { "a", { 20, 10, -6 }, { 30, -10, 3 } } }, { 40, -2, 12 },
             { 60, 2, -6 }))
    return 16;
  if (!maps ({ { "a", { 20, 10, -6 }, { 30, -10, 3 } },
               { "b", { 60, -10, 14 }, { 50, 0, 13 } } },
             { 40, -2, 12 }, { 40, -4, 12 }))
    return 17;
  if (!maps ({ { "a", { 20, 10, -6 }, { 16, 20.75f, .5f } },
               { "b", { 60, -10, 14 }, { 36, -1.75f, 15.5f } },
               { "c", { 50, 6, 2 }, { 32, 19.5f, 11 } } },
             { 40, -2, 12 }, { 27.5f, 7.5f, 11.5f }))
    return 18;
  if (!maps ({ { "a", { 0, 0, 0 }, { 5, -3, 1 } } }, { 10, 2, 3 },
             { 15, -1, 4 }))
    return 19;
  if (!maps ({ { "a", { 20, 0, 0 }, { 22, -10, 0 } },
               { "b", { 40, 0, 0 }, { 42, 0, 0 } } },
             { 30, 2, -2 }, { 32, -3, -2 }))
    return 20;
}
