/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/chart/tool.h"
#include "codecs/input.h"
#include "dt_hl_lab_to_rgb_cpu.h"
#include "runtime/point.h"

#include <fstream>
#include <glib/gi18n.h>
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

void
_set_colors (document &doc, const std::filesystem::path &path,
             std::vector<lab> colors)
{
  doc.it8 = std::move (colors);
  doc.reference.reset ();
  doc.reference_path = path;
}
}

image_buffer
open_image (const std::filesystem::path &path, bool lab_pfm)
{
  return _read (path, lab_pfm).rgb;
}

std::filesystem::path
document::suggested_csv () const
{
  auto path = reference_path.empty () ? layout_path : reference_path;
  path.replace_extension (".csv");
  while (path == source_path || path == layout_path || path == reference_path)
    {
      path.replace_extension ();
      path += "-chart.csv";
    }
  return path;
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
      doc.automatic_name = doc.automatic_name
                           && doc.name == doc.source_path.stem ().string ();
      if (doc.automatic_name)
        doc.name = path.stem ().string ();
      doc.source_path = path;
      break;
    case file::pattern:
      {
        std::ifstream source (path);
        if (!source)
          throw std::runtime_error ("cannot read chart layout");
        doc.pattern = read_cht (source);
        doc.layout_path = path;
        doc.it8.clear ();
        if (!doc.reference)
          doc.reference_path.clear ();
        break;
      }
    case file::colors:
      if (doc.pattern.cells.empty ())
        throw std::invalid_argument ("open a chart layout before an IT8 file");
      _set_colors (doc, path, read_it8 (path, doc.pattern));
      break;
    case file::reference:
      doc.reference
          = _read (path, lab_pfm, doc.source ? doc.source->corners : unit);
      doc.it8.clear ();
      doc.reference_path = path;
      break;
    }
}

void
load (document &doc, std::span<const std::filesystem::path> paths)
{
  if (!paths.empty ())
    load (doc, file::image, paths[0], doc.lab_pfm);
  if (paths.size () > 1)
    load (doc, file::pattern, paths[1], doc.lab_pfm);
  if (paths.size () < 3)
    return;
  const auto &reference = paths[2];
  try
    {
      if (auto colors = try_read_it8 (reference, doc.pattern))
        _set_colors (doc, reference, std::move (*colors));
      else
        load (doc, file::reference, reference, doc.lab_pfm);
    }
  catch (const std::bad_alloc &)
    {
      throw;
    }
  catch (const std::exception &error)
    {
      g_autofree char *name = g_filename_display_basename (reference.c_str ());
      g_autofree char *message = g_strdup_printf (
          _ ("invalid chart reference '%s' - %s"), name, error.what ());
      throw std::invalid_argument (message);
    }
}

document
open (std::span<const std::filesystem::path> paths, bool lab_pfm)
{
  document result;
  result.lab_pfm = lab_pfm;
  load (result, paths);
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
