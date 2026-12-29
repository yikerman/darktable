/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "ir/prepare.h"
#include "ops/rawprepare/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/actions.hpp"
#include "ui/gui/module_defaults.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <cmath>
#include <glib/gi18n.h>
#include <numeric>
#include <utility>

namespace dt::ops
{
namespace
{
using kind = panel_element::kind;
constexpr auto black_levels = std::to_array<panel_element> (
    { { "black/0", N_ ("black level 0"), kind::slider },
      { "black/1", N_ ("black level 1"), kind::slider },
      { "black/2", N_ ("black level 2"), kind::slider },
      { "black/3", N_ ("black level 3"), kind::slider } });
constexpr auto channel_gains = std::to_array<panel_element> (
    { { "gain/red", N_ ("red gain"), kind::slider },
      { "gain/green", N_ ("green gain"), kind::slider },
      { "gain/blue", N_ ("blue gain"), kind::slider },
      { "gain/fourth", N_ ("fourth channel gain"), kind::slider } });
constexpr auto crop_margins = std::to_array<panel_element> (
    { { "left", N_ ("crop left"), kind::slider },
      { "top", N_ ("crop top"), kind::slider },
      { "right", N_ ("crop right"), kind::slider },
      { "bottom", N_ ("crop bottom"), kind::slider } });
constexpr panel_element white_point{ "white", N_ ("white point"),
                                     kind::slider };
constexpr panel_element reset_gains{ "reset_gains", N_ ("reset sensor gains"),
                                     kind::button };

struct controls
{
  panel_context context;
  instance_id id;
  rawprepare_settings initial;
  bool mono;
  bool attached = true;
  std::optional<gesture> active{};
  std::array<GtkWidget *, 4> black{}, gains{}, borders{};
  GtkWidget *flat_field = nullptr;
  GtkWidget *white = nullptr, *warning = nullptr, *reset_gains = nullptr;

  const input_facts &
  facts () const
  {
    return context.original->facts;
  }

  void
  finish (bool cancel)
  {
    if (const auto ending = std::exchange (active, {}))
      context.actions.send (ending->session, end_drag{ *ending, cancel });
  }

  float
  black_value (const raw_levels &levels, int index) const
  {
    if (!mono)
      return levels.black[index];
    const auto average
        = std::accumulate (levels.black.begin (), levels.black.end (), 0.f)
          / 4;
    return context.original->integer_mosaic () ? std::round (average)
                                               : average;
  }

  bauhaus::limits
  codes (float current, float reset, bool is_black) const
  {
    const bool integer = !facts ().floating_raw;
    const auto highest = !is_black ? raw_levels::max_code
                         : integer
                             ? raw_levels::max_code - 1.f
                             : std::nextafter (raw_levels::max_code, 0.f);
    // old edits can hold fractional levels above the last integer code
    const auto limit = std::max ({ highest, reset, current });
    return { .max = limit,
             .step = integer ? 1. : .0001,
             .reset = reset,
             .digits = integer ? 0u : 4u,
             .soft_max
             = integer ? 16384. : std::clamp (facts ().white, 1.f, limit),
             .strict_entry = true };
  }

  std::array<int, 4>
  margins (const rawprepare_settings &p) const
  {
    const auto &f = facts ();
    const auto &r = f.active;
    return p.borders.value_or (std::array{ r.x, r.y,
                                           f.full.width - r.x - r.width,
                                           f.full.height - r.y - r.height });
  }

  void
  refresh (const rawprepare_settings &p)
  {
    const auto levels = p.sensor_levels (facts ());
    mono = monochrome_sensor (context.editor.current ());
    const auto camera = initial.sensor_levels (facts ());
    for (int i = 0; i < 4; ++i)
      {
        if (black[i])
          {
            gtk_widget_set_visible (black[i], i == 0 || !mono);
            const auto value = black_value (levels, i);
            bauhaus::set_value (black[i], value,
                                codes (value, black_value (camera, i), true));
          }
        if (borders[i])
          bauhaus::set_value (borders[i], margins (p)[i]);
      }
    bauhaus::set_value (white, levels.white,
                        codes (levels.white, camera.white, false));
    gtk_widget_set_visible (warning,
                            levels.effective_white () != levels.white);
    if (flat_field)
      bauhaus::set_choice (flat_field, p.flat_field);
    if (reset_gains)
      {
        const auto reference = sensor_gains (p, facts ());
        for (int i = 0; i < (facts ().fourth ? 4 : 3); ++i)
          bauhaus::set_value (gains[i], reference[i]);
        gtk_widget_set_sensitive (reset_gains, p.reference_gains
                                                   != initial.reference_gains);
      }
  }

  void
  change (drag_phase phase, double value, const control_change &update)
  {
    if (!attached)
      return;
    const auto session = context.editor.id ();
    if (phase == drag_phase::begin)
      active = context.actions.begin (session, id);
    else if (phase == drag_phase::update)
      {
        const auto *item = context.find (id);
        if (!item || !active)
          return;
        auto next = update (item->params, value);
        if (next == item->params
            || context.actions.send (
                   session, replace_settings{ id, std::move (next), active })
                   == action_result::rejected)
          refresh (present (context.find<rawprepare_settings> (id)));
      }
    else
      finish (phase == drag_phase::cancel);
  }
};
}

std::span<const panel_element>
rawprepare_actions ()
{
  static const auto controls = []
    {
      std::vector<panel_element> actions;
      actions.append_range (black_levels);
      actions.push_back (white_point);
      actions.append_range (channel_gains);
      actions.push_back (reset_gains);
      actions.emplace_back (
          "flat_field",
          slider_spec (rawprepare_settings::name, "flat_field").label,
          kind::dropdown);
      actions.append_range (crop_margins);
      return actions;
    }();
  return controls;
}

panel_content
rawprepare_panel (const panel_context &context, instance_id id)
{
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  if (!context.original)
    return { GTK_WIDGET (box) };
  const auto &facts = context.original->facts;
  const auto initial = module_defaults (context, rawprepare_settings::name, id)
                           .as<rawprepare_settings> ();
  auto owner = std::make_shared<controls> (
      context, id, initial, facts.kind () == input_kind::monochrome);
  const auto defaults = initial.sensor_levels (facts);
  const auto p = present (context.find<rawprepare_settings> (id));
  const auto levels = p.sensor_levels (facts);
  const auto add = [&] (const panel_element &element, bauhaus::limits bounds,
                        float shown, const char *tip, auto update)
    {
      const control_change apply
          = [weak = std::weak_ptr (owner), update] (const settings &params,
                                                    double value) -> settings
        {
          auto s = weak.lock ();
          if (!s || !s->attached)
            return params;
          auto p = params.as<rawprepare_settings> ();
          update (*s, p, float (value));
          return p;
        };
      auto *w = bauhaus::slider (
          _ (element.label), bounds, shown,
          [weak = std::weak_ptr (owner), apply] (drag_phase phase, double next)
            {
              if (auto s = weak.lock ())
                s->change (phase, next, apply);
            });
      gtk::attach<field_address> (w, id, element.key);
      gtk::attach<control_change> (w, apply);
      gtk_widget_set_tooltip_text (w, tip);
      gtk_box_append (box, w);
      return w;
    };
  const bool linear = facts.kind () == input_kind::linear_raw;
  for (int i = 0; i < (owner->mono ? 1 : linear ? 3 : 4); ++i)
    {
      const auto current = owner->black_value (levels, i);
      const auto codes
          = owner->codes (current, owner->black_value (defaults, i), true);
      owner->black[i] = add (
          black_levels[i], codes, current, _ (black_levels[i].label),
          [i] (const controls &s, rawprepare_settings &next, float value)
            {
              auto selected = next.sensor_levels (s.facts ());
              if (s.mono)
                selected.black.fill (value);
              else
                selected.black[i] = value;
              if (s.facts ().kind () == input_kind::linear_raw)
                {
                  const auto &black = selected.black;
                  const auto avg = (black[0] + black[1] + black[2]) / 3;
                  selected.black[3]
                      = s.facts ().floating_raw ? avg : std::round (avg);
                }
              next.levels = selected;
            });
    }
  owner->white
      = add (white_point, owner->codes (levels.white, defaults.white, false),
             levels.white, _ (white_point.label),
             [] (const controls &s, rawprepare_settings &next, float value)
               {
                 auto selected = next.sensor_levels (s.facts ());
                 selected.white = value;
                 next.levels = selected;
               });
  owner->warning = gtk_label_new (_ ("invalid white point"));
  gtk_widget_add_css_class (owner->warning, "warning");
  gtk_label_set_xalign (GTK_LABEL (owner->warning), 0);
  gtk_widget_set_tooltip_text (
      owner->warning,
      _ ("the white point is not above the black level.\n"
         "the maximum value is used instead, set a correct white point"));
  gtk_box_append (box, owner->warning);

  if (facts.traits ().color_sensor ())
    {
      const auto defaults = sensor_gains (initial, facts);
      const auto current = sensor_gains (p, facts);
      for (int i = 0; i < (facts.fourth ? 4 : 3); ++i)
        owner->gains[i] = add (
            channel_gains[i],
            { .min = std::min (1e-6f, defaults[i]),
              .max = std::max (1e6f, defaults[i]),
              .step = .001,
              .reset = defaults[i],
              .digits = 3,
              .soft_min = .25,
              .soft_max = 4,
              .strict_entry = true },
            current[i], _ ("override the camera reference gain"),
            [i] (const controls &s, rawprepare_settings &next, float value)
              {
                auto reference = sensor_gains (next, s.facts ());
                reference[i] = value;
                next.reference_gains = reference;
              });
      owner->reset_gains = gtk_button_new_with_label (_ (reset_gains.label));
      gtk::attach<field_address> (owner->reset_gains, id, reset_gains.key);
      gtk::on (
          owner->reset_gains, "clicked",
          [weak = std::weak_ptr (owner)]
            {
              auto s = weak.lock ();
              if (!s || !s->attached)
                return;
              if (auto next = s->context.find<rawprepare_settings> (s->id))
                {
                  next->reference_gains = s->initial.reference_gains;
                  s->context.actions.send (s->context.editor.id (),
                                           replace_settings{ s->id, *next });
                }
            });
      gtk_box_append (box, owner->reset_gains);
    }
  if (linear ? facts.post_gain : facts.pre_gain)
    {
      const auto &spec = slider_spec (rawprepare_settings::name, "flat_field");
      owner->flat_field = bauhaus::chooser (
          _ (spec.label),
          { { 0, _ ("disabled") }, { 1, _ ("embedded GainMap") } },
          p.flat_field,
          [weak = std::weak_ptr (owner)] (int value)
            {
              if (auto s = weak.lock (); s && s->attached)
                if (auto next = s->context.find<rawprepare_settings> (s->id))
                  {
                    next->flat_field = value;
                    s->context.actions.send (s->context.editor.id (),
                                             replace_settings{ s->id, *next });
                  }
            },
          int (initial.flat_field));
      gtk::attach<field_address> (owner->flat_field, id, spec.key);
      gtk_widget_set_tooltip_text (
          owner->flat_field,
          _ ("raw flat field correction to compensate for lens shading"));
      gtk_box_append (box, owner->flat_field);
    }
  if (context.preferences && context.preferences->get (allow_editing_crop))
    {
      gtk_box_append (box, gtk_label_new (C_ ("section", "crop")));
      static constexpr std::array tips{ N_ ("crop left border"),
                                        N_ ("crop top border"),
                                        N_ ("crop right border"),
                                        N_ ("crop bottom border") };
      for (int i = 0; i < 4; ++i)
        {
          const int size = i % 2 ? facts.full.height : facts.full.width;
          if (size <= 1)
            continue;
          owner->borders[i]
              = add (crop_margins[i],
                     { .max = double (std::min (65535, size - 1)),
                       .step = 1,
                       .reset = double (owner->margins (initial)[i]),
                       .digits = 0,
                       .soft_max = double (std::min (256, size - 1)),
                       .strict_entry = true },
                     owner->margins (p)[i], _ (tips[i]),
                     [i, size] (const controls &s, rawprepare_settings &next,
                                float value)
                       {
                         auto margins = s.margins (next);
                         if (value >= size - margins[i ^ 2])
                           return;
                         margins[i] = int (value);
                         next.borders = margins;
                       });
        }
    }
  owner->refresh (p);
  return { GTK_WIDGET (box),
           [owner]
             {
               owner->attached = false;
               owner->finish (true);
               for (auto *w : owner->black)
                 if (w)
                   bauhaus::set_change (w, {});
               bauhaus::set_change (owner->white, {});
               for (auto *w : owner->borders)
                 if (w)
                   bauhaus::set_change (w, {});
               for (auto *w : owner->gains)
                 if (w)
                   bauhaus::set_change (w, {});
             },
           [owner] (const instance &item)
             {
               if (owner->attached)
                 owner->refresh (item.params.as<rawprepare_settings> ());
             },
           owner->black[0] };
}
}
