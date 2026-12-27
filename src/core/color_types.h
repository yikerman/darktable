/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include "core/hdr-transfer-constants.h"

#ifdef __cplusplus
#include <string.h>

namespace dt
{
// a separate plane or raw mosaic has no color model yet
enum class color_model
{
  none,
  rgb,
  lab,
  cmyk,
  xyz
};
}
#endif

// max iccprofile file name length
#define DT_IOP_COLOR_ICC_LEN 512

// ICC rendering intent codes
typedef enum dt_iop_color_intent_t
{
  DT_INTENT_PERCEPTUAL = 0,
  DT_INTENT_RELATIVE_COLORIMETRIC = 1,
  DT_INTENT_SATURATION = 2,
  DT_INTENT_ABSOLUTE_COLORIMETRIC = 3,
  DT_INTENT_LAST
} dt_iop_color_intent_t;

typedef enum dt_colorspaces_color_profile_type_t
{
  DT_COLORSPACE_NONE = -1,
  DT_COLORSPACE_FILE = 0,
  DT_COLORSPACE_SRGB = 1,
  DT_COLORSPACE_ADOBERGB = 2,
  DT_COLORSPACE_LIN_REC709 = 3,
  DT_COLORSPACE_LIN_REC2020 = 4,
  DT_COLORSPACE_XYZ = 5,
  DT_COLORSPACE_LAB = 6,
  DT_COLORSPACE_INFRARED = 7,
  DT_COLORSPACE_DISPLAY = 8,
  DT_COLORSPACE_EMBEDDED_ICC = 9,
  DT_COLORSPACE_EMBEDDED_MATRIX = 10,
  DT_COLORSPACE_STANDARD_MATRIX = 11,
  DT_COLORSPACE_ENHANCED_MATRIX = 12,
  DT_COLORSPACE_VENDOR_MATRIX = 13,
  DT_COLORSPACE_ALTERNATE_MATRIX = 14,
  DT_COLORSPACE_BRG = 15,
  DT_COLORSPACE_DISPLAY2 = 19,
  DT_COLORSPACE_REC709 = 20,
  DT_COLORSPACE_PROPHOTO_RGB = 21,
  DT_COLORSPACE_PQ_REC2020 = 22,
  DT_COLORSPACE_HLG_REC2020 = 23,
  DT_COLORSPACE_PQ_P3 = 24,
  DT_COLORSPACE_HLG_P3 = 25,
  DT_COLORSPACE_DISPLAY_P3 = 26,
  DT_COLORSPACE_FORWARD_MATRIX = 27,
  DT_COLORSPACE_DNG_LOOK = 28,
  DT_COLORSPACE_SRGB_TRC_REC2020 = 29,
  DT_COLORSPACE_LAST = 30
} dt_colorspaces_color_profile_type_t;

// the linear RGB spaces that a picture can be edited in
static inline bool
linear_working (const dt_colorspaces_color_profile_type_t type)
{
  return type == DT_COLORSPACE_LIN_REC709 || type == DT_COLORSPACE_LIN_REC2020
         || type == DT_COLORSPACE_PROPHOTO_RGB;
}

// how far the colors of an original may reach
namespace dt
{
enum class color_gamut
{
  unlimited,
  rec709,
  adobe_rgb,
  rec2020,
  srgb
};

inline constexpr auto default_working = DT_COLORSPACE_LIN_REC2020;
}

/* CIE 1931 chromaticity, with the digits of the built-in profiles */
#define DT_D65_X .31271
#define DT_D65_Y .32902

/* Built-in CICP HDR profiles use RGB transfer functions, not ICC shapers. */
static inline int
dt_colorspaces_hdr_transfer (const dt_colorspaces_color_profile_type_t type)
{
  switch (type)
    {
    case DT_COLORSPACE_PQ_REC2020:
    case DT_COLORSPACE_PQ_P3:
      return DT_HDR_PQ;
    case DT_COLORSPACE_HLG_REC2020:
      return DT_HDR_HLG_REC2020;
    case DT_COLORSPACE_HLG_P3:
      return DT_HDR_HLG_P3;
    default:
      return DT_HDR_NONE;
    }
}

// a profile and all that is chosen with it: the image output of an edit, the
// one that replaces it for an export, or the device of a soft proof. it is
// passed on as a whole, never merged with another one
typedef struct dt_color_target_t
{
  dt_colorspaces_color_profile_type_t type; // DT_COLORSPACE_NONE: no target
  char filename[DT_IOP_COLOR_ICC_LEN];      // locator only, bind ICC bytes
                                            // separately
  dt_iop_color_intent_t intent;
  int bpc;
  float peak; // nits
} dt_color_target_t;

static const dt_color_target_t DT_COLOR_TARGET_NONE
    = { DT_COLORSPACE_NONE, "", DT_INTENT_PERCEPTUAL, 0, 0.f };

static inline int
dt_color_target_uses_profile (dt_colorspaces_color_profile_type_t type)
{
  return type == DT_COLORSPACE_FILE || type == DT_COLORSPACE_DISPLAY
         || type == DT_COLORSPACE_DISPLAY2
         || type == DT_COLORSPACE_EMBEDDED_ICC;
}

static inline bool
linear_input (dt_colorspaces_color_profile_type_t type)
{
  return linear_working (type) || type == DT_COLORSPACE_XYZ
         || type == DT_COLORSPACE_INFRARED;
}

static inline bool
builtin_input (dt_colorspaces_color_profile_type_t type)
{
  switch (type)
    {
    case DT_COLORSPACE_BRG:
    case DT_COLORSPACE_LAB:
    case DT_COLORSPACE_SRGB:
    case DT_COLORSPACE_ADOBERGB:
    case DT_COLORSPACE_REC709:
    case DT_COLORSPACE_DISPLAY_P3:
    case DT_COLORSPACE_SRGB_TRC_REC2020:
      return true;
    default:
      return linear_input (type)
             || dt_colorspaces_hdr_transfer (type) != DT_HDR_NONE;
    }
}

static inline int
dt_color_output_supported (dt_colorspaces_color_profile_type_t type)
{
  return dt_color_target_uses_profile (type)
         || (builtin_input (type) && type != DT_COLORSPACE_INFRARED
             && type != DT_COLORSPACE_LAB);
}

static inline dt_color_target_t
dt_color_target_select (const dt_color_target_t *image,
                        const dt_color_target_t *replacement)
{
  return replacement->type == DT_COLORSPACE_NONE ? *image : *replacement;
}

// what a soft proof is set to
typedef struct dt_proof_settings_t
{
  dt_color_target_t device; // DT_COLORSPACE_NONE: no proof
  int paper;                // show paper white and black as they are
} dt_proof_settings_t;

static const dt_proof_settings_t DT_PROOF_NONE = { DT_COLOR_TARGET_NONE, 0 };

#ifdef __cplusplus
inline bool
operator== (const dt_color_target_t &a, const dt_color_target_t &b)
{
  return a.type == b.type && !strcmp (a.filename, b.filename)
         && a.intent == b.intent && a.bpc == b.bpc && a.peak == b.peak;
}

inline bool
operator== (const dt_proof_settings_t &a, const dt_proof_settings_t &b)
{
  return a.device == b.device && a.paper == b.paper;
}
#endif
