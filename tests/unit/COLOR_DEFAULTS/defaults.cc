/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "runtime/camera_profile.h"
#include "runtime/photo.h"
#include "runtime/point.h"
#include "session/prepare_import.h"
#include "tests/unit/COLOR_BOUNDARY/camera.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;

static void
_matrix (const decoded_image &decoded,
         dt_colorspaces_color_profile_type_t type,
         const std::array<double, 3> &xyz)
{
  auto image = *initial_edit (decoded);
  image.color.profile = type;
  const auto saved
      = decode_edit (encode_edit (checked (validate_order (image))));
  check (*saved == image && matches (*saved, decoded));
  const auto gains = camera_levels (saved, original_frame (decoded));
  const camera_profile transform (decoded.facts, image.color, {},
                                  image.working, gains);
  const auto &matrix = std::get<camera_profile::linear> (transform.colors);
  const auto &to_xyz = working_profile (image.working).to_xyz;
  for (int channel = 0; channel < 3; ++channel)
    {
      double v = 0;
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
          v += .25 * (i + 1) * matrix[3 * i + j] * to_xyz[3 * j + channel];
      close (v, xyz[channel], 2e-5);
    }
}

static void
_matrices (const std::filesystem::path &file)
{
  write_sensor (file, { input_kind::bayer }, sensor_signal,
                [] (TIFF *t)
                  {
                    TIFFSetField (t, TIFFTAG_MAKE, "Canon");
                    TIFFSetField (t, TIFFTAG_UNIQUECAMERAMODEL,
                                  "Canon EOS 400D");
                  });
  const auto known = decode_source (pinned_source::read (file).value ());
  check (known.facts.matrices.size () == 3);
  check (known.facts.dng
         && known.facts.dng->standard == known.facts.xyz_to_camera);
  // RGB (.25, .50, .75) through the D50 colorants of the corresponding
  // profiles in common/colorspaces.c:486-645 at 568e41788a
  _matrix (known, DT_COLORSPACE_ENHANCED_MATRIX,
           { .31820955, .37370614, .65398450 });
  _matrix (known, DT_COLORSPACE_VENDOR_MATRIX,
           { .40556626, .43281530, .62099594 });
  _matrix (known, DT_COLORSPACE_ALTERNATE_MATRIX,
           { .31970502, .36731108, .64638958 });
  if constexpr (DT_TEST_RAWSPEED)
    for (const auto &[make, model] :
         { std::pair{ "Canon", "Canon EOS 400D DIGITAL" },
           std::pair{ "SAMSUNG", "NX100" } })
      {
        write_sensor (file, { input_kind::bayer }, sensor_signal,
                      [&] (TIFF *t)
                        {
                          TIFFSetField (t, TIFFTAG_MAKE, make);
                          TIFFSetField (t, TIFFTAG_MODEL, model);
                        });
        const auto alias = decode_source (pinned_source::read (file).value ());
        check (alias.facts.matrices.size () == 3);
      }
  dng_tags tags;
  tags.calibration_d65[1] = .05;
  for (const auto compression :
       { COMPRESSION_NONE, COMPRESSION_ADOBE_DEFLATE })
    {
      write_sensor (file, { input_kind::bayer }, sensor_signal,
                    [&] (TIFF *t)
                      {
                        TIFFSetField (t, TIFFTAG_COMPRESSION, compression);
                        write_dng_profile (t, tags, { .5, 1, .7 });
                      });
      const auto raw = decode_source (pinned_source::read (file).value ());
      check (raw.facts.dng && raw.facts.dng->standard
             && raw.facts.xyz_to_camera);
      const auto embedded
          = times (times (scaling (tags.balance), tags.calibration_d65),
                   tags.color_d65);
      for (int i = 0; i < 9; ++i)
        {
          close ((*raw.facts.dng->standard)[i], tags.color_d65[i], 1e-5);
          close ((*raw.facts.xyz_to_camera)[i], embedded[i], 1e-5);
        }
      auto standard = *initial_edit (raw);
      standard.color.profile = DT_COLORSPACE_STANDARD_MATRIX;
      check (matches (standard, raw));
    }
  write_sensor (file, { input_kind::bayer });
  const auto unknown = decode_source (pinned_source::read (file).value ());
  check (unknown.facts.matrices.empty ());
  auto missing = *initial_edit (unknown);
  for (auto type :
       { DT_COLORSPACE_ENHANCED_MATRIX, DT_COLORSPACE_VENDOR_MATRIX,
         DT_COLORSPACE_ALTERNATE_MATRIX })
    {
      missing.color.profile = type;
      check (!matches (missing, unknown));
    }
}

int
main (int argc, char **argv)
{
  const profile paths;
  const auto file = paths.output / "chart.tif";
  write_chart (file);
  const auto source = pinned_source::read (file).value ();
  const auto decoded = decode_source (source);
  check (decoded.facts.encoding == DT_COLORSPACE_LIN_REC709);
  check (decoded.facts.working == DT_COLORSPACE_LIN_REC2020);
  close (decoded.rgb () (0, 1, 0), .6274, .0001);
  check (initial_edit (decoded)->working == DT_COLORSPACE_LIN_REC2020);
  check (prepare_import (file).defaults->working == DT_COLORSPACE_LIN_REC2020);
  check (edit{}.working == DT_COLORSPACE_LIN_REC2020);
  check (edit{}.output.bpc);
  auto imported = prepare_import (file);
  set_output (imported, DT_COLORSPACE_PQ_REC2020);
  check (imported.defaults->output.peak == 1000
         && imported.defaults->output.bpc);
  const auto sensor = paths.output / "sensor.dng";
  _matrices (sensor);
  write_bayer (sensor);
  check (prepare_import (sensor).defaults->working
         == DT_COLORSPACE_LIN_REC2020);
  if (argc > 1)
    {
      const auto camera = std::filesystem::path (argv[1]) / "mire1.cr2";
      const auto raw = pinned_source::read (camera).value ();
      const auto decoded_raw = decode_source (raw);
      check (initial_edit (decoded_raw)->working == DT_COLORSPACE_LIN_REC2020);
      check (decoded_raw.facts.matrices.size () == 1);
      _matrix (decoded_raw, DT_COLORSPACE_ENHANCED_MATRIX,
               { .30601971, .37451312, .67569078 });
      check (initial_edit (decode_source (raw, decode_quality::camera_preview))
                 ->working
             == DT_COLORSPACE_LIN_REC2020);
    }
}
