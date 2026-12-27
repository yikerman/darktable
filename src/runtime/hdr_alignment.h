/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/camera_facts.h"
#include "core/decoded_image.h"

#include <stop_token>

namespace dt
{
struct hdr_settings
{
  bool auto_align = true, auto_reference = false;
  double proxy_scale = .625, feature_gamma = 2.2, clahe_clip = 0;
  int sift_keypoints = 5000;
  bool debug_images = false;
  bool operator== (const hdr_settings &) const = default;
};

struct hdr_frame
{
  decoded_image original;
  metadata_fields camera;
};

struct hdr_result
{
  image_buffer mosaic;
  input_facts camera;
  std::size_t reference;
  metadata_fields metadata;
};

bool hdr_alignment_available ();
image_buffer normalized_mosaic (const decoded_image &raw);
hdr_result merge_hdr (std::size_t count,
                      const std::function<hdr_frame (std::size_t)> &read,
                      const hdr_settings &settings = {},
                      std::stop_token stop = {});
}
