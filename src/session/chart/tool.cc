/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/tool.h"

#include <algorithm>
#include <fstream>
#include <glib.h>
#include <sstream>

namespace dt::chart
{
void
load (document &doc, file slot, const std::filesystem::path &path,
      bool lab_pfm)
{
  switch (slot)
    {
    case file::image:
      doc.source = sheet{ open_image (path, lab_pfm) };
      doc.name = path.stem ().string ();
      break;
    case file::pattern:
      {
        std::ifstream source (path);
        if (!source)
          throw std::runtime_error ("cannot read chart layout");
        doc.pattern = read_cht (source);
        doc.it8.clear ();
        break;
      }
    case file::colors:
      if (doc.pattern.cells.empty ())
        throw std::invalid_argument ("open a chart layout before an IT8 file");
      doc.it8 = read_it8 (path, doc.pattern);
      doc.reference.reset ();
      break;
    case file::reference:
      doc.reference = sheet{ open_image (path, lab_pfm),
                             doc.source ? doc.source->corners : unit };
      doc.it8.clear ();
      break;
    }
}

document
open (std::span<const std::filesystem::path> paths, bool lab_pfm)
{
  document result;
  if (!paths.empty ())
    load (result, file::image, paths[0], lab_pfm);
  if (paths.size () > 1)
    load (result, file::pattern, paths[1], lab_pfm);
  if (paths.size () > 2)
    {
      auto suffix = paths[2].extension ().string ();
      std::ranges::transform (suffix, suffix.begin (),
                              [] (char c) { return g_ascii_tolower (c); });
      const bool tabular = suffix == ".it8" || suffix == ".cie"
                           || suffix == ".cgats" || suffix == ".txt";
      load (result, tabular ? file::colors : file::reference, paths[2],
            lab_pfm);
    }
  return result;
}

calibration
measure (const document &doc)
{
  if (!doc.source || doc.pattern.cells.empty ())
    throw std::invalid_argument ("choose an image and a chart layout");
  auto read = [&] (const sheet &sheet)
    { return sample (doc.pattern, sheet.rgb, sheet.corners, sheet.shrink); };
  const auto samples = read (*doc.source);
  const auto targets = doc.reference ? read (*doc.reference) : doc.it8;
  calibration result{ doc.name, doc.description, {} };
  for (std::size_t i = 0; i < samples.size (); ++i)
    {
      const auto &patch = doc.pattern.cells[i];
      if (targets.empty () && !patch.expected)
        throw std::invalid_argument ("choose an IT8 file or reference image");
      result.patches.push_back (
          { patch.name, samples[i],
            targets.empty () ? *patch.expected : targets.at (i) });
    }
  return result;
}

void
save (const calibration &data, const std::filesystem::path &path)
{
  std::ostringstream csv;
  write_csv (csv, data);
  GError *error = nullptr;
  if (!g_file_set_contents_full (path.c_str (), csv.view ().data (),
                                 csv.view ().size (),
                                 G_FILE_SET_CONTENTS_CONSISTENT, 0644, &error))
    {
      std::string message = error->message;
      g_error_free (error);
      throw std::runtime_error (message);
    }
}
}
