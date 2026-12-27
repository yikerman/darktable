/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "session/jobs/export_batch.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <cmath>
#include <lcms2.h>

using namespace dt;

struct target_case
{
  dt_colorspaces_color_profile_type_t type;
  cmsCIExyYTRIPLE primaries;
  double white;
  std::uint16_t half_white;
  std::array<double, 3> shaper;
};

static bool
_profile (TIFF *file, const target_case &expected)
{
  std::uint32_t size;
  void *bytes;
  if (!TIFFGetField (file, TIFFTAG_ICCPROFILE, &size, &bytes))
    return false;
  std::unique_ptr<void, decltype (&cmsCloseProfile)> profile (
      cmsOpenProfileFromMem (bytes, size), cmsCloseProfile);
  auto *p = profile.get ();
  if (!p || cmsGetColorSpace (p) != cmsSigRgbData || !cmsIsMatrixShaper (p))
    return false;
  const bool linear = expected.type == DT_COLORSPACE_LIN_REC709;
  const auto *xy = static_cast<const cmsCIExyYTRIPLE *> (
      cmsReadTag (p, cmsSigChromaticityTag));
  const auto near = [] (cmsCIExyY a, cmsCIExyY b)
    { return std::abs (a.x - b.x) < .00001 && std::abs (a.y - b.y) < .00001; };
  if (!xy || !near (xy->Red, expected.primaries.Red)
      || !near (xy->Green, expected.primaries.Green)
      || !near (xy->Blue, expected.primaries.Blue))
    return false;
  if (!linear
      && (cmsGetProfileVersion (p) != 2.4
          || !(cmsGetHeaderFlags (p) & cmsEmbeddedProfileTrue)))
    return false;

  for (auto tag : { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag })
    {
      const auto *trc
          = static_cast<const cmsToneCurve *> (cmsReadTag (p, tag));
      if (!trc || bool (cmsIsToneCurveLinear (trc)) != linear)
        return false;
      if (!linear && cmsGetToneCurveEstimatedTableEntries (trc) != 4096)
        return false;
      constexpr std::array code{ 0.f, .25f, .75f };
      for (std::size_t i = 0; i < code.size (); ++i)
        if (std::abs (cmsEvalToneCurveFloat (trc, code[i])
                      - expected.shaper[i])
            > .00002)
          return false;
    }
  return pinned_asset ({ static_cast<const std::uint8_t *> (bytes), size })
             .id ()
         == builtin_icc (expected.type).id ();
}

template <typename T>
static bool
_read (const pinned_export &job, const target_case &expected)
{
  const auto result = deliver_file (job);
  if (result.status != file_status::delivered)
    throw std::runtime_error (result.message);
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFOpen (job.output.path.c_str (), "r"), TIFFClose);
  auto *t = file.get ();
  std::uint16_t bits, format, channels;
  char *title;
  const auto depth = job.request->options.depth;
  std::array<T, 20> row;
  if (!t || !TIFFGetField (t, TIFFTAG_BITSPERSAMPLE, &bits)
      || bits != sizeof (T) * 8
      || !TIFFGetField (t, TIFFTAG_SAMPLEFORMAT, &format)
      || format
             != (depth == precision::u16 ? SAMPLEFORMAT_UINT
                                         : SAMPLEFORMAT_IEEEFP)
      || !TIFFGetField (t, TIFFTAG_SAMPLESPERPIXEL, &channels) || channels != 4
      || !TIFFGetField (t, TIFFTAG_DOCUMENTNAME, &title)
      || std::string_view (title) != "sun & snow" || !_profile (t, expected)
      || TIFFScanlineSize (t) != sizeof (row)
      || TIFFReadScanline (t, row.data (), 0) < 0)
    return false;
  if (depth == precision::f16)
    return row[15] == 0x3b00 && row[16] == expected.half_white
           && (expected.type != DT_COLORSPACE_LIN_REC709
               || (row[1] == 0xb400 && row[2] == 0x4000));
  const double scale = depth == precision::u16 ? 65535 : 1;
  return std::abs (row[15] / scale - .875) < .00001
         && std::abs (row[16] / scale - expected.white) < .00003
         && (expected.type != DT_COLORSPACE_LIN_REC709
             || (row[1] == -.25f && row[2] == 2.f));
}

int
main ()
{
  cases::profile paths;
  const auto formats = export_formats ();
  const auto tiff = std::ranges::find (formats, export_format::tiff,
                                       &export_format_info::format);
  if (tiff == formats.end () || tiff->depths.empty ()
      || tiff->depths.front () != precision::u16
      || !std::ranges::contains (tiff->depths, precision::f16))
    return 4;

  const auto original = paths.home / "chart.tif";
  cases::write_chart (original);
  const auto source = pinned_source::read (original).value ();
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC709;

  constexpr cmsCIExyYTRIPLE rec2020{ { .708, .292, 1 },
                                     { .17, .797, 1 },
                                     { .131, .046, 1 } };
  constexpr cmsCIExyYTRIPLE p3{ { .68, .32, 1 },
                                { .265, .69, 1 },
                                { .15, .06, 1 } };
  constexpr cmsCIExyYTRIPLE rec709{ { .64, .33, 1 },
                                    { .3, .6, 1 },
                                    { .15, .06, 1 } };
  // 203 nits through ST 2084 or BT.2100. the ICC HLG shaper includes
  // beta = 0.04 as in common/colorspaces.c:359
  constexpr std::array pq{ 0., .00051542, .09833779 };
  constexpr std::array hlg{ .00053333, .02613333, .27883656 };
  for (const auto &expected :
       { target_case{ DT_COLORSPACE_PQ_REC2020, rec2020, .58068888, 0x38a5,
                      pq },
         target_case{ DT_COLORSPACE_PQ_P3, p3, .58068888, 0x38a5, pq },
         target_case{ DT_COLORSPACE_HLG_REC2020, rec2020, .74987737, 0x3a00,
                      hlg },
         target_case{ DT_COLORSPACE_HLG_P3, p3, .74987737, 0x3a00, hlg },
         target_case{
             DT_COLORSPACE_LIN_REC709, rec709, 1., 0x3c00, { 0, .25, .75 } } })
    {
      image.output.type = expected.type;
      image.output.peak = 1000;
      const auto root = cases::valid (image);
      const auto job = [&] (precision depth)
        {
          render_options options{ { 0, 0, 5, 3 } };
          options.depth = depth;
          const auto name = std::to_string (expected.type) + "-"
                            + std::to_string (int (depth)) + ".tif";
          export_output output{ paths.output / name };
          output.metadata["title"] = "sun & snow";
          return pin_export (root, resources, options, output);
        };
      if (!_read<float> (job (precision::f32), expected))
        return 1;
      if (expected.type != DT_COLORSPACE_LIN_REC709
          && !_read<std::uint16_t> (job (precision::u16), expected))
        return 2;
      if (!_read<std::uint16_t> (job (precision::f16), expected))
        return 3;
    }
}
