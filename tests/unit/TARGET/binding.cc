/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/bound_target.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <lcms2.h>

using namespace dt;

int
main ()
{
  cases::profile paths;
  auto file = paths.output / "paper.icc";
  const dt_color_target_t target{ DT_COLORSPACE_FILE, "paper.icc",
                                  DT_INTENT_RELATIVE_COLORIMETRIC, 1, 900 };
  const dt_color_target_t hdr{ DT_COLORSPACE_PQ_P3, "", DT_INTENT_PERCEPTUAL,
                               1, 4000 };
  const auto device = cmsCreate_sRGBProfile ();
  if (!cmsSaveProfileToFile (device, file.c_str ()))
    return 1;
  const auto before = pinned_asset::read (file);
  const auto delivery = bind_delivery (target, before, {});
  if (delivery.settings.peak != 203 || !delivery.settings.bpc
      || delivery.model != color_model::rgb)
    return 2;

  const auto proof = bind_proof (target, before);
  if (proof.settings.peak != 900 || proof.linear_rgb
      || proof.device != device_kind::matrix_display
      || proof.profile != before)
    return 9;
  cmsSetDeviceClass (device, cmsSigOutputClass);
  if (!cmsSaveProfileToFile (device, file.c_str ()))
    return 10;
  const auto paper = bind_proof (target, pinned_asset::read (file));
  if (paper.settings.peak != 203 || paper.device != device_kind::printer)
    return 11;

  cmsSetHeaderRenderingIntent (device, INTENT_SATURATION);
  if (!cmsSaveProfileToFile (device, file.c_str ()))
    return 3;
  cmsCloseProfile (device);
  const auto after = bind_target (target, pinned_asset::read (file));
  if (after == delivery || after.profile->id () == delivery.profile->id ()
      || delivery.profile->id () != before->id ())
    return 4;

  display_targets view{ after, delivery, true };
  view.monitor = bind_target (hdr);
  view.proof.reset ();
  if (delivery.profile->id () != before->id ()
      || delivery.settings.intent != target.intent)
    return 5;
  const auto replaced = bind_delivery (target, {}, view.monitor);
  if (replaced.settings.type != DT_COLORSPACE_PQ_P3 || replaced.settings.bpc
      || replaced.settings.peak != 4000 || replaced.profile)
    return 6;

  std::filesystem::remove (file);
  try
    {
      bind_target (target, pinned_asset::read (file));
      return 7;
    }
  catch (const std::invalid_argument &)
    {
    }
  std::ofstream (file) << "corrupt";
  try
    {
      bind_target (target, pinned_asset::read (file));
      return 8;
    }
  catch (const std::invalid_argument &)
    {
    }
}
