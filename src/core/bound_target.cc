/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/bound_target.h"

#include <lcms2.h>
#include <stdexcept>

namespace dt
{
bool
bound_target::operator== (const bound_target &other) const
{
  return settings == other.settings && model == other.model
         && linear_rgb == other.linear_rgb && device == other.device
         && profile.has_value () == other.profile.has_value ()
         && (!profile || profile->id () == other.profile->id ());
}

using icc_handle = std::unique_ptr<void, decltype (&cmsCloseProfile)>;

static icc_handle
_open (const pinned_asset &profile)
{
  const auto bytes = profile.bytes ();
  if (bytes.empty () || bytes.size () > UINT32_MAX)
    throw std::invalid_argument ("invalid ICC length");
  icc_handle icc (cmsOpenProfileFromMem (bytes.data (), bytes.size ()),
                  cmsCloseProfile);
  if (!icc)
    throw std::invalid_argument ("invalid ICC profile");
  return icc;
}

static bool
_matrix_rgb (cmsHPROFILE icc)
{
  // LUT profiles can also advertise a misleading fallback matrix
  if (!cmsIsMatrixShaper (icc))
    return false;
  for (int direction : { LCMS_USED_AS_INPUT, LCMS_USED_AS_OUTPUT })
    for (int intent = 0; intent < DT_INTENT_LAST; ++intent)
      if (cmsIsCLUT (icc, intent, direction))
        return false;
  return true;
}

static bool
_linear_rgb (cmsHPROFILE icc)
{
  if (!_matrix_rgb (icc))
    return false;
  for (auto tag : { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag })
    {
      const auto curve = static_cast<cmsToneCurve *> (cmsReadTag (icc, tag));
      if (!curve || !cmsIsToneCurveLinear (curve))
        return false;
    }
  return true;
}

bool
linear_profile (const pinned_asset &profile)
{
  const auto icc = _open (profile);
  return cmsGetColorSpace (icc.get ()) == cmsSigRgbData
         && _linear_rgb (icc.get ());
}

bool
profile_has_intents (const pinned_asset &profile)
{
  const auto icc = _open (profile);
  const auto model = cmsGetColorSpace (icc.get ());
  return model == cmsSigCmykData
         || (model == cmsSigRgbData && !_matrix_rgb (icc.get ()));
}

static bound_target
_bind (dt_color_target_t t, std::optional<pinned_asset> profile, bool proof)
{
  if (t.intent < DT_INTENT_PERCEPTUAL || t.intent >= DT_INTENT_LAST)
    throw std::invalid_argument ("invalid rendering intent");
  const bool external = dt_color_target_uses_profile (t.type);
  if (external != profile.has_value ())
    throw std::invalid_argument ("missing or unexpected ICC profile");
  auto model = color_model::rgb;
  auto device = device_kind::matrix_display;
  bool linear = t.type == DT_COLORSPACE_LIN_REC709
                || t.type == DT_COLORSPACE_LIN_REC2020
                || t.type == DT_COLORSPACE_PROPHOTO_RGB;
  if (profile)
    {
      const auto icc = _open (*profile);
      switch (cmsGetColorSpace (icc.get ()))
        {
        case cmsSigCmykData:
          model = color_model::cmyk;
          device = device_kind::printer;
          break;
        case cmsSigRgbData:
          linear = _linear_rgb (icc.get ());
          if (cmsGetDeviceClass (icc.get ()) == cmsSigOutputClass)
            device = device_kind::printer;
          else if (!_matrix_rgb (icc.get ()))
            device = device_kind::lut_display;
          break;
        default:
          throw std::invalid_argument ("unsupported ICC channels");
        }
      if (proof
          && !cmsIsIntentSupported (icc.get (), INTENT_RELATIVE_COLORIMETRIC,
                                    LCMS_USED_AS_INPUT))
        throw std::invalid_argument ("unsupported ICC proof direction");
      if (!cmsIsIntentSupported (icc.get (), t.intent, LCMS_USED_AS_OUTPUT))
        throw std::invalid_argument ("unsupported ICC output intent");
    }
  else if (!dt_color_output_supported (t.type))
    throw std::invalid_argument ("unsupported output profile");

  const auto transfer = dt_colorspaces_hdr_transfer (t.type);
  if (transfer == DT_HDR_PQ)
    {
      if (!(t.peak >= DT_HDR_REFERENCE_WHITE_NITS + 1
            && t.peak <= DT_HDR_PQ_PEAK_NITS))
        t.peak = DT_HDR_DEFAULT_PEAK_NITS;
    }
  else if (transfer)
    t.peak = DT_HDR_HLG_PEAK_NITS;
  else if (!(proof ? device == device_kind::matrix_display : linear)
           || !(t.peak >= DT_HDR_REFERENCE_WHITE_NITS
                && t.peak <= DT_HDR_PQ_PEAK_NITS))
    t.peak = DT_HDR_REFERENCE_WHITE_NITS;
  t.bpc = t.bpc && t.intent == DT_INTENT_RELATIVE_COLORIMETRIC;
  return { t, std::move (profile), model, linear, device };
}

bound_target
bind_target (dt_color_target_t t, std::optional<pinned_asset> profile)
{
  return _bind (t, std::move (profile), false);
}

bound_target
bind_proof (dt_color_target_t t, std::optional<pinned_asset> profile)
{
  return _bind (t, std::move (profile), true);
}

bound_target
bind_delivery (dt_color_target_t image, std::optional<pinned_asset> profile,
               const std::optional<bound_target> &replacement)
{
  return replacement ? *replacement : bind_target (image, std::move (profile));
}
}
