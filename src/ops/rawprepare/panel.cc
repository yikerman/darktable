/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "ir/prepare.h"
#include "ops/rawprepare/settings.h"
#include "ui/gtk_ffi.hpp"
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
struct controls
{
  panel_context context;
  instance_id id;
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

  rawprepare_settings
  defaults () const
  {
    const auto &spec = operation (rawprepare_settings::name);
    return present (spec.initial (facts ())).params.as<rawprepare_settings> ();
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
    for (int i = 0; i < 4; ++i)
      {
        if (black[i])
          {
            gtk_widget_set_visible (black[i], i == 0 || !mono);
            bauhaus::set_value (black[i], black_value (levels, i));
          }
        if (borders[i])
          bauhaus::set_value (borders[i], margins (p)[i]);
      }
    bauhaus::set_value (white, levels.white);
    gtk_widget_set_visible (warning,
                            levels.effective_white () != levels.white);
    if (flat_field)
      bauhaus::set_choice (flat_field, p.flat_field);
    if (reset_gains)
      {
        const auto reference = sensor_gains (p, facts ());
        for (int i = 0; i < (facts ().fourth ? 4 : 3); ++i)
          bauhaus::set_value (gains[i], reference[i]);
        gtk_widget_set_sensitive (
            reset_gains, p.reference_gains != defaults ().reference_gains);
      }
  }

  void
  change (drag_phase phase, double value, auto update)
  {
    if (!attached)
      return;
    const auto session = context.editor.id ();
    if (phase == drag_phase::begin)
      active = context.actions.begin (session, id);
    else if (phase == drag_phase::update)
      {
        auto p = context.find<rawprepare_settings> (id);
        if (!p || !active)
          return;
        update (*this, *p, float (value));
        if (context.actions.send (session, replace_settings{ id, *p, active })
            == action_result::rejected)
          refresh (present (context.find<rawprepare_settings> (id)));
      }
    else
      finish (phase == drag_phase::cancel);
  }
};
}

panel_content
rawprepare_panel (const panel_context &context, instance_id id)
{
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  if (!context.original)
    return { GTK_WIDGET (box) };
  const auto &facts = context.original->facts;
  auto owner = std::make_shared<controls> (
      context, id, facts.kind () == input_kind::monochrome);
  const auto initial = owner->defaults ();
  const auto defaults = initial.sensor_levels (facts);
  const auto p = present (context.find<rawprepare_settings> (id));
  const auto levels = p.sensor_levels (facts);
  const auto add = [&] (const char *label, bauhaus::limits bounds, float value,
                        const char *tip, auto update)
    {
      auto *w = bauhaus::slider (label, bounds, value,
                                 [weak = std::weak_ptr (owner),
                                  update] (drag_phase phase, double next)
                                   {
                                     if (auto s = weak.lock ())
                                       s->change (phase, next, update);
                                   });
      gtk_widget_set_tooltip_text (w, tip);
      gtk_box_append (box, w);
      return w;
    };
  static constexpr std::array labels{ N_ ("black level 0"),
                                      N_ ("black level 1"),
                                      N_ ("black level 2"),
                                      N_ ("black level 3") };
  const bool integer = !facts.floating_raw;
  const bool linear = facts.kind () == input_kind::linear_raw;
  bauhaus::limits codes{ .max = std::max (raw_levels::max_code, facts.white),
                         .step = integer ? 1. : .0001,
                         .digits = integer ? 0u : 4u,
                         .soft_max
                         = integer ? 16384. : std::max (1.f, facts.white) };
  for (int i = 0; i < (owner->mono ? 1 : linear ? 3 : 4); ++i)
    {
      codes.reset = owner->black_value (defaults, i);
      const auto *label = _ (labels[i]);
      owner->black[i] = add (
          label, codes, owner->black_value (levels, i), label,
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
  codes.reset = defaults.white;
  owner->white
      = add (_ ("white point"), codes, levels.white, _ ("white point"),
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
      static constexpr std::array labels{ N_ ("red gain"), N_ ("green gain"),
                                          N_ ("blue gain"),
                                          N_ ("fourth channel gain") };
      for (int i = 0; i < (facts.fourth ? 4 : 3); ++i)
        owner->gains[i] = add (
            _ (labels[i]),
            { .min = std::min (1e-6f, defaults[i]),
              .max = std::max (1e6f, defaults[i]),
              .step = .001,
              .reset = defaults[i],
              .digits = 3,
              .soft_min = .25,
              .soft_max = 4 },
            current[i], _ ("override the camera reference gain"),
            [i] (const controls &s, rawprepare_settings &next, float value)
              {
                auto reference = sensor_gains (next, s.facts ());
                reference[i] = value;
                next.reference_gains = reference;
              });
      owner->reset_gains
          = gtk_button_new_with_label (_ ("reset sensor gains"));
      gtk::on (
          owner->reset_gains, "clicked",
          [weak = std::weak_ptr (owner)]
            {
              auto s = weak.lock ();
              if (!s || !s->attached)
                return;
              if (auto next = s->context.find<rawprepare_settings> (s->id))
                {
                  next->reference_gains = s->defaults ().reference_gains;
                  s->context.actions.send (s->context.editor.id (),
                                           replace_settings{ s->id, *next });
                }
            });
      gtk_box_append (box, owner->reset_gains);
    }
  if (linear ? facts.post_gain : facts.pre_gain)
    {
      owner->flat_field = bauhaus::chooser (
          _ ("flat field correction"),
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
            });
      gtk::attach<field_address> (owner->flat_field, id, "flat_field");
      gtk_widget_set_tooltip_text (
          owner->flat_field,
          _ ("raw flat field correction to compensate for lens shading"));
      gtk_box_append (box, owner->flat_field);
    }
  if (context.preferences && context.preferences->get (allow_editing_crop))
    {
      gtk_box_append (box, gtk_label_new (C_ ("section", "crop")));
      static constexpr std::array names{ N_ ("crop left"), N_ ("crop top"),
                                         N_ ("crop right"),
                                         N_ ("crop bottom") };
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
              = add (_ (names[i]),
                     { .max = double (std::min (65535, size - 1)),
                       .step = 1,
                       .reset = double (owner->margins (initial)[i]),
                       .digits = 0,
                       .soft_max = double (std::min (256, size - 1)) },
                     owner->margins (p)[i], _ (tips[i]),
                     [i, size] (const controls &s, rawprepare_settings &next,
                                float value)
                       {
                         auto margins = s.margins (next);
                         margins[i] = std::min (int (value),
                                                size - margins[i ^ 2] - 1);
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
