/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/tool.h"
#include "tests/unit/CHART_SOURCE/inputs.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/profile.h"

#include <cmath>

using namespace dt;
using namespace dt::chart;
using cases::check;

int
main ()
{
  cases::profile paths;
  const auto source = paths.home / "source.pfm",
             layout = paths.home / "grid.cht",
             target = paths.home / "reference.pfm";
  cases::chart_layout (layout);
  cases::chart_pfm (source, { 50, 4, -3 });
  cases::chart_pfm (target, { 65, -8, 7 });

  const auto table = paths.home / "target.it8";
  std::ofstream (table)
      << "CGATS.17\nNUMBER_OF_FIELDS 4\nBEGIN_DATA_FORMAT\n"
         "SAMPLE_ID LAB_L LAB_A LAB_B\nEND_DATA_FORMAT\nNUMBER_OF_SETS "
         "1\nBEGIN_DATA\nA1 53 -8 12\nEND_DATA\n";
  const auto it8 = measure (open (std::array{ source, layout, table }, true));
  check (it8.patches.front ().reference == lab{ 53, -8, 12 });
  for (const auto *name : { "a.ti3", "a.Ti3", "a.CGATS", "a.cie", "a.txt" })
    {
      const auto path = paths.home / name;
      std::filesystem::copy_file (table, path);
      check (measure (open (std::array{ source, layout, path }, true)) == it8);
    }
  const auto malformed = paths.home / "bad.ti3";
  std::ofstream (malformed) << "CGATS.17\n";
  check (cases::refuses (
      [&] { open (std::array{ source, layout, malformed }, false); }));

  const std::array files{ source, layout, target };
  const auto measured = measure (open (files, true));
  // the full-frame box covers 18 by 18 samples, including a black border
  const auto light = [] (double l, int area)
    { return (l + 16) * std::cbrt (16. * 16 / area) - 16; };
  cases::close (measured.patches.front ().source[0], light (50, 18 * 18),
                1e-6);
  cases::close (measured.patches.front ().reference[0], light (65, 18 * 18),
                1e-6);
  check (it8.patches.front ().source == measured.patches.front ().source);

  auto doc = open (files, false);
  doc.name = "custom";
  doc.description = "daylight";
  constexpr quad adjusted{
    { { .05, .1 }, { .95, .1 }, { .95, .9 }, { .05, .9 } }
  };
  doc.source->corners = adjusted;
  doc.source->shrink = .25;
  doc.reference->shrink = 0;
  const auto linear = measure (doc);
  doc.set_lab_pfm (true);
  const auto converted = measure (doc);
  cases::close (converted.patches.front ().source[0], light (50, 18 * 16),
                1e-6);
  cases::close (converted.patches.front ().reference[0], light (65, 20 * 20),
                1e-6);
  check (converted.name == "custom" && converted.description == "daylight");
  for (int i = 0; i < 3; ++i)
    {
      doc.set_lab_pfm (false);
      check (measure (doc) == linear);
      doc.set_lab_pfm (true);
      check (measure (doc) == converted);
    }
  load (doc, file::colors, table, true);
  check (!doc.reference
         && measure (doc).patches.front ().source
                == converted.patches.front ().source);
  doc.set_lab_pfm (false);
  check (measure (doc).patches.front ().reference == lab{ 53, -8, 12 });
  check (measure (doc).patches.front ().source
         == linear.patches.front ().source);

  // the decoder identifies a PFM, even when the name says otherwise
  const auto ordinary = paths.home / "ordinary.pfm";
  std::ofstream (ordinary) << "P3\n1 1\n255\n20 120 230\n";
  auto mixed = open (std::array{ ordinary, layout, target }, false);
  const auto unchanged = measure (mixed).patches.front ().source;
  mixed.set_lab_pfm (true);
  const auto patch = measure (mixed).patches.front ();
  check (patch.source == unchanged
         && patch.reference == measured.patches.front ().reference);
  load (doc, file::reference, ordinary, false);
  check (doc.reference->corners == adjusted && doc.it8.empty ());
  doc.set_lab_pfm (true);
  const auto replaced = measure (doc).patches.front ();
  check (replaced.source == converted.patches.front ().source
         && replaced.reference == unchanged);
}
