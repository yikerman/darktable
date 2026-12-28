/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/custom_primaries.h"
#include "ops/primaries/settings.h"
#include "runtime/matrix.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dt::ops
{
namespace
{
struct pair
{
  const char *hue, *purity;
  std::size_t primary;
};

constexpr std::array controls{
  pair{ "red_hue", "red_purity", 0 }, pair{ "green_hue", "green_purity", 1 },
  pair{ "blue_hue", "blue_purity", 2 },
  pair{ "achromatic_tint_hue", "achromatic_tint_purity", 0 }
};

cmsVEC3
display_primary (const slider_profile &profile,
                 const primary_triangle &triangle, std::size_t index,
                 double hue, double desaturation)
{
  const auto &srgb = working_profile (DT_COLORSPACE_LIN_REC709);
  auto rgb = applied (matrix_of (srgb.from_xyz),
                      primary_xyz (triangle.rotated (index, hue, 1)));
  const auto offset = -std::min (0., std::ranges::min (rgb.n)) + desaturation;
  for (auto &channel : rgb.n)
    channel += offset;
  // desaturate in sRGB before fitting the actual display gamut
  rgb = applied (matrix_of (profile.from_srgb), rgb);
  const auto low = std::min (0., std::ranges::min (rgb.n));
  const auto peak = std::ranges::max (rgb.n) - low;
  for (auto &channel : rgb.n)
    channel = (channel - low) / peak;
  return rgb;
}

template <class Color>
void
paint (const slider_profile &profile, GtkWidget *slider, Color at)
{
  std::vector<bauhaus::stop> stops;
  constexpr int count = 20;
  for (int i = 0; i != count; ++i)
    {
      const double position = double (i) / (count - 1);
      const auto rgb = at (position);
      stops.push_back (
          { position, profile.encode (rgb.n[0], rgb.n[1], rgb.n[2]) });
    }
  bauhaus::set_gradient (slider, std::move (stops));
}

panel_content
build (const panel_context &context, instance_id id, bool quick)
{
  auto panel = field_panel (context, id, quick);
  struct swatches
  {
    pair fields;
    GtkWidget *hue, *purity;
    float previous_hue = 0;
  };
  struct palette
  {
    slider_profile profile;
    dt_colorspaces_color_profile_type_t previous = DT_COLORSPACE_NONE;
    std::vector<swatches> gradients;
  };
  auto colors = std::make_shared<palette> ();
  for (const auto &fields : controls)
    if (auto *hue = field_control (panel, fields.hue))
      colors->gradients.push_back (
          { fields, hue, field_control (panel, fields.purity) });

  const auto repaint
      = [&editor = context.editor, colors] (const instance &item)
    {
      const auto working = editor.current ()->working;
      const auto changed
          = std::exchange (colors->previous, working) != working;
      const auto &profile = colors->profile;
      const primary_triangle triangle (working_profile (working));
      for (auto &[fields, hue, purity, previous_hue] : colors->gradients)
        {
          const auto &range
              = slider_spec (primaries_settings::name, fields.hue);
          if (changed)
            paint (profile, hue,
                   [&] (double t)
                     {
                       return display_primary (
                           profile, triangle, fields.primary,
                           std::lerp (range.min, range.max, t), .4);
                     });
          const auto angle = item.params.get (fields.hue);
          if (purity && (changed || angle != previous_hue))
            {
              const auto rgb = display_primary (profile, triangle,
                                                fields.primary, angle, 0);
              const auto &limits
                  = slider_spec (primaries_settings::name, fields.purity);
              const auto tint = fields.purity == controls.back ().purity;
              const auto start = limits.min + (tint ? 0. : 1.);
              const auto span = (limits.max - limits.min) * (tint ? 5. : 1.);
              paint (
                  profile, purity,
                  [&] (double t)
                    {
                      const auto amount = std::min (start + t * span, 1.);
                      return cmsVEC3{ { std::lerp (1., rgb.n[0], amount),
                                        std::lerp (1., rgb.n[1], amount),
                                        std::lerp (1., rgb.n[2], amount) } };
                    });
            }
          previous_hue = angle;
        }
    };
  panel.display = [colors, repaint, &editor = context.editor,
                   id] (const slider_profile &profile)
    {
      colors->profile = profile;
      colors->previous = DT_COLORSPACE_NONE;
      if (const auto *item = find_instance (*editor.current (), id))
        repaint (*item);
    };
  panel.refresh
      = [refresh = std::move (panel.refresh), repaint] (const instance &item)
    {
      refresh (item);
      repaint (item);
    };
  panel.refresh (present (context.find (id)));
  return panel;
}
}

panel_content
primaries_panel (const panel_context &context, instance_id id)
{
  return build (context, id, false);
}

panel_content
primaries_quick (const panel_context &context, instance_id id)
{
  return build (context, id, true);
}
}
