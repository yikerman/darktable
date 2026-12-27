/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "runtime/camera_profile.h"
#include "runtime/tiles.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using cases::check, cases::close;

constexpr std::array profiles{ DT_COLORSPACE_SRGB,
                               DT_COLORSPACE_ADOBERGB,
                               DT_COLORSPACE_LIN_REC709,
                               DT_COLORSPACE_REC709,
                               DT_COLORSPACE_LIN_REC2020,
                               DT_COLORSPACE_PQ_REC2020,
                               DT_COLORSPACE_HLG_REC2020,
                               DT_COLORSPACE_PQ_P3,
                               DT_COLORSPACE_HLG_P3,
                               DT_COLORSPACE_DISPLAY_P3,
                               DT_COLORSPACE_SRGB_TRC_REC2020,
                               DT_COLORSPACE_PROPHOTO_RGB,
                               DT_COLORSPACE_XYZ,
                               DT_COLORSPACE_LAB,
                               DT_COLORSPACE_INFRARED,
                               DT_COLORSPACE_BRG };

static void
_camera (const pinned_source &source, const pinned_source &chart)
{
  const auto raw = decode_source (source);
  const auto original
      = decode_source (chart, decode_quality::full, DT_COLORSPACE_LIN_REC709);
  auto image = *initial_edit (raw);
  check (raw.facts.mosaic () && image.color.profile == DT_COLORSPACE_NONE);
  // use a small region of the actual sensor after demosaic
  if (raw.facts.backend != raw_backend::tiff)
    {
      std::erase_if (image.stack,
                     [&] (const instance &item)
                       {
                         return operation (item.params.name)
                                    .formats (image.input.kind)
                                    .reads
                                == picture::rgb;
                       });
      image.working = DT_COLORSPACE_LIN_REC709;
      const auto area = photo_bounds (image, raw);
      const pixel_rect patch{ area.x + area.width / 2,
                              area.y + area.height / 2, 8, 8 };
      revision_resources available;
      available.originals.emplace (source.id (), source);
      const auto render = [&] (auto type)
        {
          image.color.profile = type;
          const auto request = capture_request (
              checked (validate_order (image)), available, { patch });
          return evaluate_tiled (request, raw, memory_budget (1 << 29)).pixels;
        };
      const auto linear = render (DT_COLORSPACE_LIN_REC709);
      const auto infrared = render (DT_COLORSPACE_INFRARED);
      const auto srgb = render (DT_COLORSPACE_SRGB);
      for (int y = patch.y; y < patch.y + patch.height; ++y)
        for (int x = patch.x; x < patch.x + patch.width; ++x)
          for (int c = 0; c < 3; ++c)
            {
              close (infrared (x, y, c), linear (x, y, 2 - c), 1e-6);
              const auto v = std::max (0.f, linear (x, y, c));
              check (v < 1);
              close (srgb (x, y, c),
                     v < .04045 ? v / 12.92
                                : std::pow ((v + .055) / 1.055, 2.4),
                     1e-6);
            }
    }
  const auto gains
      = camera_levels (checked (validate_order (image)), original_frame (raw));
  for (const auto working :
       { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
         DT_COLORSPACE_PROPHOTO_RGB })
    {
      image.working = working;
      for (const auto type : profiles)
        {
          image.color.profile = type;
          const auto saved
              = decode_edit (encode_edit (checked (validate_order (image))));
          check (*saved == image && matches (*saved, raw));
          const auto assigned = decode_source (chart, decode_quality::full,
                                               { working, { type } });
          check (assigned.facts.samples == color_model::rgb
                 && assigned.facts.assigned.type == type);
          const camera_profile transform (raw.facts, saved->color, {}, working,
                                          gains);
          const auto rgb = on_host (
              [&] (device_chain &chain)
                { return apply_profile (chain, original.rgb (), transform); });
          for (int i = 0; i < 15; ++i)
            {
              for (int c = 0; c < 3; ++c)
                close (rgb (i % 5, i / 5, c),
                       assigned.rgb () (i % 5, i / 5, c), 5e-6);
              check (rgb (i % 5, i / 5, 3) == cases::chart[i][3]
                     && assigned.rgb () (i % 5, i / 5, 3)
                            == cases::chart[i][3]);
            }
        }
    }
}

static void
_samples (const pinned_source &chart)
{
  const auto decode = [&] (dt_colorspaces_color_profile_type_t type)
    {
      return decode_source (chart, decode_quality::full,
                            { DT_COLORSPACE_LIN_REC709, { type } })
          .rgb ();
    };
  // a neutral code of one half, in units of reference white
  const auto gray = [&] (auto type, double value)
    {
      const auto rgb = decode (type);
      for (int i = 0; i < 3; ++i)
        close (rgb (3, 0, i), value, 2e-5);
    };
  for (auto type : { DT_COLORSPACE_SRGB, DT_COLORSPACE_DISPLAY_P3,
                     DT_COLORSPACE_SRGB_TRC_REC2020, DT_COLORSPACE_BRG })
    gray (type, std::pow (.555 / 1.055, 2.4));
  gray (DT_COLORSPACE_ADOBERGB, std::pow (.5, 563. / 256));
  gray (DT_COLORSPACE_REC709, std::pow (.599 / 1.099, 1 / .45));
  const double p = std::pow (.5, 32. / 2523);
  for (auto type : { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_PQ_P3 })
    gray (type, (10000. / 203)
                    * std::pow ((p - .8359375) / (18.8515625 - 18.6875 * p),
                                16384. / 2610));
  for (auto type : { DT_COLORSPACE_HLG_REC2020, DT_COLORSPACE_HLG_P3 })
    gray (type, (1000. / 203) * std::pow (1. / 12, 1.2));

  const auto bgr = decode (DT_COLORSPACE_INFRARED),
             brg = decode (DT_COLORSPACE_BRG);
  for (int c = 0; c < 3; ++c)
    {
      close (bgr (0, 0, c), cases::chart[0][2 - c], 1e-6);
      close (brg (4, 1, c),
             std::pow ((cases::chart[9][(c + 1) % 3] + .055) / 1.055, 2.4),
             1e-6);
    }
  double exponent = 0;
  for (double x : { .7, .8, .9 })
    exponent += std::log (std::pow ((x + .055) / 1.055, 2.4)) / std::log (x);
  close (brg (0, 0, 0), 0, 1e-6);
  close (brg (0, 0, 1), std::pow (2., exponent / 3.), 1e-5);
  // D50 XYZ to linear sRGB, ICC matrix rounded to four decimal places
  const auto xyz = decode (DT_COLORSPACE_XYZ);
  close (xyz (0, 1, 0), 3.1342, 1e-4);
  close (xyz (0, 1, 1), -.9787, 1e-4);
  close (xyz (0, 1, 2), .0720, 1e-4);
  const auto lab = decode (DT_COLORSPACE_LAB);
  for (int c = 0; c < 3; ++c)
    close (lab (0, 1, c), 27. / 24389, 1e-7);
}

int
main (int argc, char **argv)
{
  const cases::profile paths;
  const auto path = paths.output / "inputs.tif";
  cases::write_chart (path);
  const auto chart = pinned_source::read (path).value ();
  _samples (chart);
  if (argc == 1)
    cases::write_bayer (path);
  _camera (
      pinned_source::read (argc == 1 ? path : std::filesystem::path (argv[1]))
          .value (),
      chart);
}
