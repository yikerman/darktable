/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/output_tags.h"
#include "codecs/decoders/decoder.h"
#include "codecs/input.h"

namespace dt
{
std::optional<cicp_tags>
output_cicp (const bound_target &target)
{
  switch (target.settings.type)
    {
    case DT_COLORSPACE_XYZ:
      return cicp_tags{ 10, 8 };
    case DT_COLORSPACE_LIN_REC709:
      return cicp_tags{ 1, 8 };
    case DT_COLORSPACE_LIN_REC2020:
      return cicp_tags{ 9, 8 };
    case DT_COLORSPACE_SRGB:
      return cicp_tags{ 1, 13 };
    case DT_COLORSPACE_REC709:
      return cicp_tags{ 1, 1 };
    case DT_COLORSPACE_DISPLAY_P3:
      return cicp_tags{ 12, 13 };
    case DT_COLORSPACE_SRGB_TRC_REC2020:
      return cicp_tags{ 9, 13 };
    case DT_COLORSPACE_PQ_REC2020:
      return cicp_tags{ 9, 16 };
    case DT_COLORSPACE_HLG_REC2020:
      return cicp_tags{ 9, 18 };
    case DT_COLORSPACE_PQ_P3:
      return cicp_tags{ 12, 16 };
    case DT_COLORSPACE_HLG_P3:
      return cicp_tags{ 12, 18 };
    default:
      return {};
    }
}

std::optional<pinned_asset>
output_icc (const bound_target &target)
{
  if (target.profile)
    return target.profile;
  const auto type = target.settings.type;
  if (dt_colorspaces_hdr_transfer (type))
    return {};
  return builtin_icc (type);
}

pinned_asset
embedded_icc (const encoded_image &image)
{
  if (image.icc)
    return *image.icc;
  const auto &tags = image.cicp.value ();
  return builtin_icc (input_cicp (tags.primaries, tags.transfer));
}
}
