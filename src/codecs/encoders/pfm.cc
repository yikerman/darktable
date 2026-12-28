/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/encoders/netpbm.h"
#include "dt_hl_pfm_rgb_cpu.h"

namespace dt
{
extern const encoder pfm_encoder{
  [] (const encoding_job &job)
    { validate_netpbm (job, precision::f32, DT_COLORSPACE_LIN_REC709); },
  [] (int fd, const encoded_image &image, std::span<const mask_layer>,
      const encoding_job &, std::stop_token stop)
    { write_netpbm<float> (fd, image, dt_hl_pfm_rgb_cpu, stop); }
};
}
