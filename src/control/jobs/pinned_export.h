/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "control/work_queue.h"
#include "develop/render/request.h"
#include "develop/session.h"

#include <filesystem>
#include <map>
#include <string>
#include <utility>

namespace dt
{
enum class export_format { tiff, png, jpeg, ppm, pfm, copy, pdf, jxl, heif, webp, exr, j2k, avif, xcf };
enum class jpeg_sampling { automatic, yuv444, yuv440, yuv422, yuv420 };
enum class collision_policy { skip, replace };

enum class webp_hint { automatic, picture, photo, graphic };
enum class cinema_preset { none, cinema2k_24, cinema2k_48, cinema4k_24 };

enum class pdf_mode { image, draft, debug };

struct pdf_page
{
  double width_points = 210 * 72. / 25.4, height_points = 297 * 72. / 25.4;
  double margin_points = 0, dpi = 300;
  bool rotate_to_fit = false;
  pdf_mode mode = pdf_mode::image;
};

struct export_output
{
  std::filesystem::path path;
  export_format format = export_format::tiff;
  collision_policy collision = collision_policy::skip;
  std::map<std::string, std::string> metadata{};
  std::optional<int> quality{}, compression{};
  bool discard_alpha = false;
  std::optional<std::string> mask_name{};
  jpeg_sampling sampling = jpeg_sampling::automatic;
  int decoding_speed = 0;
  bool keep_profile = true;
  bool monochrome = false;
  std::optional<pdf_page> pdf{};
  webp_hint webp = webp_hint::automatic;
  cinema_preset cinema = cinema_preset::none;
};

class render_dispatch;

struct pinned_export
{
  request_ptr request;
  export_output output;
  std::shared_ptr<render_dispatch> execution{};
};

pinned_export pin_export(edit_session::snapshot root, const revision_resources &available,
                         render_options options, export_output output,
                         std::optional<bound_target> replacement = {});

[[nodiscard]] auto submit_export(work_queue &queue, pinned_export input, auto deliver)
{
  return queue.submit([input = std::move(input), deliver = std::move(deliver)](std::stop_token stop) {
    check_canceled(stop);
    // only the destination knows when cancellation gives way to publication
    return deliver(input, stop);
  });
}
}
