/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/source.h"
#include <lcms2.h>
#include <stdexcept>

namespace dt::icc
{
using profile_handle = std::unique_ptr<void, decltype (&cmsCloseProfile)>;

inline profile_handle
open (const pinned_asset &profile)
{
  const auto bytes = profile.bytes ();
  if (bytes.size () > UINT32_MAX)
    throw std::invalid_argument ("invalid ICC length");
  profile_handle result (cmsOpenProfileFromMem (bytes.data (), bytes.size ()),
                         cmsCloseProfile);
  if (!result)
    throw std::invalid_argument ("invalid ICC profile");
  return result;
}

template <typename Out, typename In>
sample_buffer<Out>
transform (const sample_buffer<In> &input, sample_format format,
           cmsHPROFILE from, cmsUInt32Number in, cmsHPROFILE to,
           cmsUInt32Number out, int intent, bool bpc)
{
  // the abstract Lab endpoint is the PCS itself, with no device intent tables
  if ((in != TYPE_LabA_FLT
       && !cmsIsIntentSupported (from, intent, LCMS_USED_AS_INPUT))
      || (out != TYPE_LabA_FLT
          && !cmsIsIntentSupported (to, intent, LCMS_USED_AS_OUTPUT)))
    throw std::invalid_argument (
        "unsupported ICC direction or rendering intent");
  const auto flags
      = cmsFLAGS_NOCACHE | (bpc ? cmsFLAGS_BLACKPOINTCOMPENSATION : 0)
        | (T_EXTRA (in) && T_EXTRA (out) ? cmsFLAGS_COPY_ALPHA : 0);
  std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
      cmsCreateTransform (from, in, to, out, intent, flags),
      cmsDeleteTransform);
  if (!transform)
    throw std::invalid_argument ("unsupported ICC transform");
  const auto r = input.bounds ();
  auto result = sample_buffer<Out>::allocate (r, format, input.grid ());
  cmsDoTransformLineStride (transform.get (), &input (r.x, r.y),
                            result.raw ()->host, r.width, r.height,
                            input.row_stride () * sizeof (In),
                            result.row_stride () * sizeof (Out), 0, 0);
  result.raw ()->set_host_dirty ();
  return result;
}
}
