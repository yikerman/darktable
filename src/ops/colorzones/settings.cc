/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/curve.h"

namespace dt::ops
{
namespace
{
using s = colorzones_settings;
using definition = operation_definition<s>;

std::vector<definition::preset>
_presets ()
{
  std::vector<definition::preset> presets;
  const auto uniform = [] (int count, double step)
    {
      curve_points result;
      for (int i = 0; i < count; ++i)
        result.push_back ({ i * step, .5 });
      return result;
    };
  s p;
  p.curves.fill (uniform (7, 1. / 7));
  auto &[l, c, h] = p.curves;
  c = { { 0, .65 }, { 3. / 16, 0 }, { 2. / 7, 0 },  { .5, 0 },
        { .51, 0 }, { 5. / 7, 0 },  { 15. / 16, 0 } };
  presets.push_back ({ N_ ("B&W: with red"), p });
  c = { { 0, .5 },     { .16, .3 },   { .25, 0 },   { 3. / 7, 0 },
        { 4. / 7, 0 }, { 5. / 7, 0 }, { 6. / 7, 0 } };
  presets.push_back ({ N_ ("B&W: with skin tones"), p });
  p.channel = zone_axis::chroma;
  p.curves.fill (uniform (8, 1. / 7));
  for (int i = 3; i < 8; ++i)
    c[i].y += (i - 2.5) / 24;
  for (int i = 4; i < 8; ++i)
    l[i].y -= (i - 3.5) * .07;
  presets.push_back ({ N_ ("polarizing filter"), p });
  p.channel = zone_axis::hue;
  p.curves.fill (uniform (7, 1. / 7));
  c[1].y = .45;
  h[1].y = .55;
  presets.push_back ({ N_ ("natural skin tones"), p });
  h[1].y = .5;
  for (auto &point : c)
    point.y = 0;
  l = { { 0, .613040 },       { .01, .613040 },     { .245283, .447962 },
        { .498113, .529201 }, { .641509, .664967 }, { .879245, .777294 },
        { .99, .613040 } };
  presets.push_back ({ N_ ("B&W: film"), p });
  p.curves.fill (uniform (8, 1. / 8));
  p.methods.fill (interpolation::monotone_hermite);
  presets.push_back ({ N_ ("HSL base setting"), p });
  return presets;
}

const auto axes
    = std::vector<const char *>{ N_ ("lightness"), N_ ("chroma"), N_ ("hue") };

std::vector<field<s>>
_fields ()
{
  std::vector<field<s>> fields{
    { .key = "channel",
      .value = &s::channel,
      .label = N_ ("select by"),
      .choices = axes,
      .tooltip
      = N_ ("choose selection criterion, will be the abscissa in the graph") },
    { .key = "mode",
      .value = &s::mode,
      .label = N_ ("process mode"),
      .choices = { N_ ("smooth"), N_ ("strong") },
      .tooltip = N_ ("choose between a smoother or stronger effect") },
    { .key = "strength",
      .value = &s::strength,
      .label = N_ ("mix"),
      .min = -200,
      .max = 200,
      .tooltip = N_ ("make effect stronger or weaker"),
      .suffix = "%" }
  };
  constexpr std::array methods{ "lightness_interpolation",
                                "chroma_interpolation", "hue_interpolation" };
  for (int i = 0; i < 3; ++i)
    {
      fields.push_back (
          { .key = axes[i],
            .value = curve_member<s> ([i] (auto &p) -> auto &
                                        { return p.curves[i]; }, 1),
            .label = axes[i],
            .hidden = true });
      fields.push_back (
          { .key = methods[i],
            .value = [i] (auto &p) -> auto & { return p.methods[i]; },
            .label = N_ ("interpolation method"),
            .choices = interpolation_choices (),
            .tooltip = N_ ("change this method if you see oscillations or "
                           "cusps in the curve\n"
                           "- cubic spline is better to produce smooth curves "
                           "but oscillates when nodes are too close\n"
                           "- centripetal is better to avoid cusps and "
                           "oscillations with close nodes but is less smooth\n"
                           "- monotonic is better for accuracy of pure "
                           "analytical functions (log, gamma, exp)"),
            .hidden = true });
    }
  return fields;
}
}

extern const operation_spec colorzones_spec = definition{
  .label = N_ ("color zones"),
  .model = color_model::lab,
  .fields = _fields (),
  .memory = [] (const s &, const operation_frame &)
    { return operation_memory{ .fixed_bytes = 3 * 65536 * sizeof (float) }; },
  .valid =
      [] (const s &p)
    {
      return p.channel != zone_axis::hue
             || std::ranges::all_of (p.curves,
                                     [] (const curve_points &curve)
                                       {
                                         return curve.front ().x > 0
                                                || curve.back ().x < 1
                                                || curve.front ().y
                                                       == curve.back ().y;
                                       });
    },
  .order = 60,
  .reading = reading_domain::complete_input,
  .presets = _presets (),
  .view = parameters<colorzones_view> ({ { .key = "axis",
                                           .value = &colorzones_view::axis,
                                           .label = N_ ("channel"),
                                           .choices = axes } }),
  .view_kind = view_result::mask,
  .couple =
      [] (operation_values &values, const operation_fields &changes)
    {
      if (const auto it = changes.find ("channel");
          it != changes.end () && it->second != values.fields.at ("channel"))
        if (const auto *axis = std::get_if<std::int32_t> (&it->second))
          values = s{ .channel = zone_axis (*axis) };
    }
};
}
