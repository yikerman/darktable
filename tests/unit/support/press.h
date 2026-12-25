/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/source.h"
#include <lcms2.h>
#include <stdexcept>
#include <vector>

namespace dt::cases
{
// tiny bidirectional ICC LUT with a tinted paper white, independent K,
// and a fixed compressed gamut. missing A2B must make proofing fail.
inline pinned_asset
press (bool reverse)
{
  std::unique_ptr<void, decltype (&cmsCloseProfile)> profile (
      cmsCreateProfilePlaceholder (nullptr), cmsCloseProfile);
  auto p = profile.get ();
  cmsSetProfileVersion (p, 2.4);
  cmsSetDeviceClass (p, cmsSigOutputClass);
  cmsSetColorSpace (p, cmsSigCmykData);
  cmsSetPCS (p, cmsSigLabData);
  const cmsCIEXYZ white{ .84, .89, .64 };
  if (!cmsWriteTag (p, cmsSigMediaWhitePointTag, &white))
    throw std::runtime_error ("white point");
  const cmsUInt16Number b2a[]{ 42000, 18000, 48000, 62000, 42000, 18000, 15000,
                               62000, 18000, 42000, 48000, 62000, 18000, 42000,
                               15000, 62000, 24000, 0,     27000, 1200,  24000,
                               0,     0,     1200,  0,     24000, 27000, 1200,
                               0,     24000, 0,     1200 };
  const cmsUInt16Number a2b[]{ 63000, 32768, 32768, 5500,  32768, 32768, 55000,
                               32768, 19000, 5100,  32768, 31000, 55000, 46000,
                               32768, 5100,  34000, 32768, 49000, 46000, 19000,
                               4800,  34000, 31000, 55000, 19000, 32768, 5100,
                               31000, 32768, 49000, 19000, 19000, 4800,  31000,
                               31000, 49000, 32768, 32768, 4800,  32768, 32768,
                               43000, 32768, 19000, 4500,  32768, 31000 };
  const auto table
      = [&] (int n, int m, const cmsUInt16Number *data, cmsTagSignature tag)
    {
      std::unique_ptr<cmsPipeline, decltype (&cmsPipelineFree)> lut (
          cmsPipelineAlloc (nullptr, n, m), cmsPipelineFree);
      if (!cmsPipelineInsertStage (
              lut.get (), cmsAT_END,
              cmsStageAllocCLut16bit (nullptr, 2, n, m, data))
          || !cmsWriteTag (p, tag, lut.get ()))
        throw std::runtime_error ("ICC fixture");
    };
  table (3, 4, b2a, cmsSigBToA0Tag);
  cmsLinkTag (p, cmsSigBToA1Tag, cmsSigBToA0Tag);
  if (reverse)
    {
      table (4, 3, a2b, cmsSigAToB0Tag);
      cmsLinkTag (p, cmsSigAToB1Tag, cmsSigAToB0Tag);
    }
  cmsUInt32Number n = 0;
  if (!cmsSaveProfileToMem (p, nullptr, &n))
    throw std::runtime_error ("ICC fixture size");
  std::vector<std::uint8_t> bytes (n);
  if (!cmsSaveProfileToMem (p, bytes.data (), &n))
    throw std::runtime_error ("ICC fixture data");
  return pinned_asset (bytes);
}
}
