/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/bilat/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
struct controls
{
  panel_context context;
  instance_id id;
  GtkWidget *mode = nullptr, *detail = nullptr, *midtone = nullptr;
  std::array<GtkWidget *, 2> grid{}, laplacian{};
  std::optional<gesture> drag{};
  std::optional<bilat_settings> shown{};
  std::array<float, 2> grid_values{ grid_coarseness, grid_contrast },
      laplacian_values{ .5f, .5f };
  bool attached = true, sending = false;

  void
  refresh (const bilat_settings &p, bool reset = false)
  {
    if (!attached || (!reset && shown == p))
      return;
    shown = p;
    const bool use_grid = p.mode == bilat_mode::grid;
    // the unused pair belongs to the panel, and history restores only
    // the parameters of the selected method
    if (reset || !sending)
      {
        grid_values = { grid_coarseness, grid_contrast };
        laplacian_values = { .5f, .5f };
      }
    (use_grid ? grid_values : laplacian_values) = { p.sigma_s, p.sigma_r };
    bauhaus::set_choice (mode, int (p.mode));
    bauhaus::set_value (detail, p.detail * 100);
    bauhaus::set_value (midtone, p.midtone);
    for (std::size_t i = 0; i < grid.size (); ++i)
      {
        bauhaus::set_value (grid[i], grid_values[i]);
        bauhaus::set_value (laplacian[i], laplacian_values[i] * 100);
      }
    for (auto *w : grid)
      gtk_widget_set_visible (w, use_grid);
    for (auto *w : laplacian)
      gtk_widget_set_visible (w, !use_grid);
    gtk_widget_set_visible (midtone, !use_grid);
  }

  void
  apply (const bilat_settings &p, std::optional<gesture> token = {})
  {
    sending = true;
    if (context.actions.send (context.editor.id (),
                              replace_settings{ id, p, token })
        == action_result::rejected)
      shown.reset ();
    if (const auto now = context.find<bilat_settings> (id))
      refresh (*now);
    sending = false;
  }

  void
  choose (bilat_mode selected)
  {
    const auto now
        = attached ? context.find<bilat_settings> (id) : std::nullopt;
    if (!now || now->mode == selected)
      return;
    const auto &pair
        = selected == bilat_mode::grid ? grid_values : laplacian_values;
    auto p = *now;
    p.mode = selected;
    p.sigma_s = pair[0];
    p.sigma_r = pair[1];
    apply (p);
  }

  void
  end (bool cancel)
  {
    if (const auto token = std::exchange (drag, {}))
      context.actions.send (token->session, end_drag{ *token, cancel });
  }

  void
  change (float bilat_settings::*field, double scale, drag_phase phase,
          double value)
  {
    if (!attached)
      return;
    if (phase == drag_phase::begin)
      drag = context.actions.begin (context.editor.id (), id);
    else if (phase == drag_phase::update)
      {
        auto p = context.find<bilat_settings> (id);
        if (p && drag)
          {
            (*p).*field = float (value / scale);
            apply (*p, drag);
          }
      }
    else
      end (phase == drag_phase::cancel);
  }
};
}

panel_content
bilat_panel (const panel_context &context, instance_id id)
{
  const auto p = present (context.find<bilat_settings> (id));
  auto owner = std::make_shared<controls> (context, id);
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  const auto slider
      = [&] (const char *label, bauhaus::limits limits,
             float bilat_settings::*field, double scale, const char *tooltip)
    {
      const double initial = limits.reset;
      auto *w = bauhaus::slider (label, std::move (limits), initial,
                                 [weak = std::weak_ptr (owner), field,
                                  scale] (drag_phase phase, double value)
                                   {
                                     if (auto s = weak.lock ())
                                       s->change (field, scale, phase, value);
                                   });
      gtk_widget_set_tooltip_text (w, tooltip);
      gtk_box_append (GTK_BOX (box), w);
      return w;
    };
  const auto &spec = operation (bilat_settings::name);
  const auto &mode = spec.fields.front ();
  owner->mode = bauhaus::chooser (
      _ (mode.label),
      { { 0, _ (mode.choices[0]) }, { 1, _ (mode.choices[1]) } }, int (p.mode),
      [weak = std::weak_ptr (owner)] (int value)
        {
          if (auto s = weak.lock ())
            s->choose (bilat_mode (value));
        },
      int (bilat_mode::laplacian));
  gtk_widget_set_tooltip_text (owner->mode, _ (mode.tooltip));
  gtk_box_append (GTK_BOX (box), owner->mode);
  const auto field = [&] (const char *key, float bilat_settings::*member)
    {
      const auto &description = slider_spec (bilat_settings::name, key);
      return slider (_ (description.label), field_limits (description), member,
                     description.display_scale, _ (description.tooltip));
    };
  owner->detail = field ("detail", &bilat_settings::detail);
  owner->grid = { slider (_ ("coarseness"), { 3, 100, 1, grid_coarseness },
                          &bilat_settings::sigma_s, 1,
                          _ ("feature size of local details (spatial sigma of "
                             "bilateral filter)")),
                  slider (_ ("contrast"), { 1, 100, 1, grid_contrast },
                          &bilat_settings::sigma_r, 1,
                          _ ("L difference to detect edges (range sigma of "
                             "bilateral filter)")) };
  const bauhaus::limits percent{
    .min = 0, .max = 200, .step = 1, .reset = 50, .suffix = "%"
  };
  auto *highlights
      = slider (_ ("highlights"), percent, &bilat_settings::sigma_r, 100,
                _ ("changes the local contrast of highlights"));
  auto *shadows = slider (_ ("shadows"), percent, &bilat_settings::sigma_s,
                          100, _ ("changes the local contrast of shadows"));
  owner->laplacian = { shadows, highlights };
  owner->midtone = field ("midtone", &bilat_settings::midtone);
  gtk::attach<field_address> (owner->mode, id, "mode");
  gtk::attach<field_address> (owner->detail, id, "detail");
  gtk::attach<field_address> (owner->midtone, id, "midtone");
  owner->refresh (p);
  return { box,
           [owner]
             {
               for (auto *w : { owner->detail, owner->midtone, owner->grid[0],
                                owner->grid[1], owner->laplacian[0],
                                owner->laplacian[1] })
                 bauhaus::set_change (w, {});
               owner->attached = false;
               owner->end (true);
             },
           [owner] (const instance &entry)
             { owner->refresh (entry.params.as<bilat_settings> ()); },
           owner->mode,
           [owner]
             {
               if (const auto now
                   = owner->context.find<bilat_settings> (owner->id))
                 owner->refresh (*now, true);
             } };
}
}
