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
const working_matrices &
working_profile (dt_colorspaces_color_profile_type_t working)
{
  // LittleCMS D50 colorants and their inverse, before ICC tag quantization.
  // use the same D65 and primaries as common/colorspaces.h:47 and
  // common/colorspaces.c:62-73
  static constexpr working_matrices rec709{
    { .4360368528f, .2224817884f, .0139223444f, .3851236708f, .7169127513f,
      .0970781896f, .1430394764f, .0606054604f, .7138994659f },
    { 3.1342349459f, -.9787409952f, .0719688246f, -1.6172575870f,
      1.9161191219f, -.2290201438f, -.4906918995f, .0334379266f,
      1.4057798558f }
  };
  static constexpr working_matrices rec2020{
    { .6734748178f, .2790405552f, -.0019327097f, .1656754613f, .6753473430f,
      .0299814409f, .1250497209f, .0456121018f, .7968512688f },
    { 1.6472501748f, -.6826166041f, .0296786699f, -.3936258491f, 1.6476094545f,
      -.0629458369f, -.2359713534f, .0128130382f, 1.2538849114f }
  };
  static constexpr working_matrices prophoto{
    { .7977007489f, .2880533175f, -.0000042096f, .1352014881f, .7118736043f,
      .0000151362f, .0312977630f, .0000730782f, .8248890734f },
    { 1.3459075878f, -.5446095271f, .0000168617f, -.2556183219f, 1.5081774366f,
      -.0000289786f, -.0510434893f, .0205298453f, 1.2122835744f }
  };
  switch (working)
    {
    case DT_COLORSPACE_PROPHOTO_RGB:
      return prophoto;
    case DT_COLORSPACE_LIN_REC709:
      return rec709;
    case DT_COLORSPACE_LIN_REC2020:
      return rec2020;
    default:
      throw std::invalid_argument ("unsupported linear working profile");
    }
}

const working_matrices &
gamut_profile (color_gamut gamut)
{
  // as above, with the primaries of common/colorspaces.c:78-82
  static constexpr working_matrices adobe{
    { .6097398959f, .3111113696f, .0194685582f, .2052789338f, .6256809500f,
      .0608792348f, .1491811704f, .0632076804f, .7445522070f },
    { 1.9625280562f, -.9787409952f, .0287117692f, -.6106672512f, 1.9161191219f,
      -.1407061237f, -.3413775011f, .0334379266f, 1.3492814109f }
  };
  switch (gamut)
    {
    case color_gamut::srgb:
    case color_gamut::rec709:
      return working_profile (DT_COLORSPACE_LIN_REC709);
    case color_gamut::adobe_rgb:
      return adobe;
    case color_gamut::rec2020:
      return working_profile (DT_COLORSPACE_LIN_REC2020);
    default:
      throw std::invalid_argument ("no primaries");
    }
}

const working_matrices &
output_primaries (dt_colorspaces_color_profile_type_t type)
{
  // LittleCMS D50 colorants and inverse from common/colorspaces.c:84-88,
  // before ICC quantization
  static constexpr working_matrices p3{
    { .5151158052f, .2411875877f, -.0010501055f, .2919851691f, .6922499407f,
      .0418803932f, .1570990403f, .0665624639f, .7840697333f },
    { 2.4040071964f, -.8422180414f, .0482060239f, -.9899332523f, 1.7988349199f,
      -.0974090025f, -.3976365924f, .0160403661f, 1.2740074396f }
  };
  const auto reordered = [] (std::array<int, 3> order)
    {
      const auto &rgb = working_profile (DT_COLORSPACE_LIN_REC709);
      working_matrices result;
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
          {
            result.to_xyz[3 * i + j] = rgb.to_xyz[3 * order[i] + j];
            result.from_xyz[3 * j + i] = rgb.from_xyz[3 * j + order[i]];
          }
      return result;
    };
  static const auto brg = reordered ({ 2, 0, 1 });
  static const auto bgr = reordered ({ 2, 1, 0 });
  switch (type)
    {
    case DT_COLORSPACE_BRG:
      return brg;
    case DT_COLORSPACE_INFRARED:
      return bgr;
    case DT_COLORSPACE_SRGB:
    case DT_COLORSPACE_REC709:
      return working_profile (DT_COLORSPACE_LIN_REC709);
    case DT_COLORSPACE_PQ_REC2020:
    case DT_COLORSPACE_HLG_REC2020:
    case DT_COLORSPACE_SRGB_TRC_REC2020:
      return working_profile (DT_COLORSPACE_LIN_REC2020);
    case DT_COLORSPACE_PQ_P3:
    case DT_COLORSPACE_HLG_P3:
    case DT_COLORSPACE_DISPLAY_P3:
      return p3;
    case DT_COLORSPACE_ADOBERGB:
      return gamut_profile (color_gamut::adobe_rgb);
    default:
      return working_profile (type);
    }
}

std::array<float, 9>
matrix_between (const working_matrices &from, const working_matrices &to)
{
  std::array<float, 9> result;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      {
        double sum = 0;
        for (int k = 0; k < 3; ++k)
          sum += double (to.from_xyz[3 * k + j]) * from.to_xyz[3 * i + k];
        result[3 * i + j] = float (sum);
      }
  return result;
}

std::array<float, 9>
input_to_working (dt_colorspaces_color_profile_type_t type,
                  dt_colorspaces_color_profile_type_t working)
{
  const auto &to = working_profile (working);
  if (type == DT_COLORSPACE_LAB || type == DT_COLORSPACE_XYZ)
    return to.from_xyz;
  const auto &from = output_primaries (type);
  if (&from == &to)
    return { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  return matrix_between (from, to);
}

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
  bool linear = linear_working (t.type);
  if (t.type == DT_COLORSPACE_XYZ)
    {
      if (proof)
        throw std::invalid_argument ("proof requires an RGB or CMYK device");
      model = color_model::xyz;
    }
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
display_targets::window_profile () const
{
  if (tones == window_encoding::monitor)
    return monitor;
  return bind_target ({ DT_COLORSPACE_SRGB, "",
                        DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                        DT_HDR_REFERENCE_WHITE_NITS });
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
