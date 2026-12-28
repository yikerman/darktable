/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/edit_switch.h"
#include "session/render_view.h"

namespace dt
{
// fractions of the visible image, including the outer edges
struct sample_box
{
  pixel_point start{ .02, .02 }, end{ .98, .98 };
  std::optional<pixel_rect>
  region (const transform<space::input, space::shown> &map,
          rect_in<space::input> input) const;
  point_in<space::shown> position (pixel_point p, pixel_rect bounds) const;
};

class exposure_suggestion
{
public:
  static std::optional<exposure_suggestion>
  from (const render_view &view, std::size_t reading, exposure_facts facts);
  bool accept (const render_view &view, bound_image &image);
  float
  ev () const
  {
    return value;
  }

private:
  exposure_suggestion (const std::shared_ptr<const view_frame> &frame,
                       instance_id instance, float value)
      : frame (frame), instance (instance), value (value)
  {
  }
  std::weak_ptr<const view_frame> frame;
  instance_id instance;
  float value;
};
}
