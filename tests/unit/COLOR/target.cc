/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/color_types.h"

using dt::color_model;
static_assert (color_model::rgb != color_model::lab
               && color_model::rgb != color_model::cmyk
               && color_model::lab != color_model::cmyk);

int
main ()
{
  const dt_color_target_t image{ DT_COLORSPACE_PQ_REC2020, "",
                                 DT_INTENT_PERCEPTUAL, 0, 4000.f };
  dt_color_target_t output{ DT_COLORSPACE_FILE, "paper.icc",
                            DT_INTENT_RELATIVE_COLORIMETRIC, 1,
                            DT_HDR_REFERENCE_WHITE_NITS };
  const auto selected = dt_color_target_select (&image, &output);
  if (selected != output
      || dt_color_target_select (&image, &DT_COLOR_TARGET_NONE) != image)
    return 1;

  output.filename[0] = 'X';
  if (strcmp (selected.filename, "paper.icc")
      || selected.type != DT_COLORSPACE_FILE
      || selected.intent != DT_INTENT_RELATIVE_COLORIMETRIC || !selected.bpc
      || selected.peak != DT_HDR_REFERENCE_WHITE_NITS)
    return 2;

  const dt_proof_settings_t proof{ selected, 1 };
  if (proof == DT_PROOF_NONE || proof.device == output)
    return 3;
}
