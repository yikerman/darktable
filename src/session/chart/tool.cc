/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/tool.h"
#include "codecs/input.h"
#include "dt_hl_lab_to_rgb_cpu.h"
#include "runtime/point.h"

#include <algorithm>
#include <fstream>
#include <glib.h>
#include <sstream>
#include <tuple>

namespace dt::chart
{
namespace
{
image_buffer
_pfm_rgb (const image_buffer &samples, bool lab)
{
  if (!lab)
    return samples;
  const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).from_xyz;
  auto converted
      = image_buffer::allocate (samples.bounds (), samples.format ());
  if (dt_hl_lab_to_rgb_cpu (samples.raw (), m[0], m[1], m[2], m[3], m[4], m[5],
                            m[6], m[7], m[8], converted.raw ()))
    throw std::runtime_error ("chart Lab conversion failed");
  return converted;
}

sheet
_read (const std::filesystem::path &path, bool lab_pfm,
       const quad &corners = unit)
{
  const auto source = pinned_source::read (path);
  if (!source)
    throw std::runtime_error ("cannot read chart image");
  const auto file = decode_source (*source, decode_quality::full,
                                   DT_COLORSPACE_LIN_REC709);
  if (!std::holds_alternative<image_buffer> (file.pixels))
    throw std::invalid_argument ("expected an RGB chart image");
  sheet result{ file.rgb (), corners };
  if (file.facts.decoder == image_decoder::pfm)
    {
      result.pfm = file.rgb ();
      result.rgb = _pfm_rgb (*result.pfm, lab_pfm);
    }
  return result;
}
}

image_buffer
open_image (const std::filesystem::path &path, bool lab_pfm)
{
  return _read (path, lab_pfm).rgb;
}

bool
document::has_pfm () const
{
  return (source && source->pfm) || (reference && reference->pfm);
}

void
document::set_lab_pfm (bool lab)
{
  if (lab == lab_pfm)
    return;
  const auto interpret = [lab] (sheet page)
    {
      if (page.pfm)
        page.rgb = _pfm_rgb (*page.pfm, lab);
      return page;
    };
  std::tie (source, reference) = std::pair{ source.transform (interpret),
                                            reference.transform (interpret) };
  lab_pfm = lab;
}

void
load (document &doc, file slot, const std::filesystem::path &path,
      bool lab_pfm)
{
  doc.set_lab_pfm (lab_pfm);
  switch (slot)
    {
    case file::image:
      doc.source = _read (path, lab_pfm);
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
      doc.reference
          = _read (path, lab_pfm, doc.source ? doc.source->corners : unit);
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
      const bool tabular = suffix == ".it8" || suffix == ".ti3"
                           || suffix == ".cie" || suffix == ".cgats"
                           || suffix == ".txt";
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
