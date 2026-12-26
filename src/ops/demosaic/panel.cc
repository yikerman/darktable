/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/settings.h"
#include "ui/panels/typed_panel.hpp"
#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
demosaic_settings
_defaults (const panel_context &context)
{
  auto p = default_demosaic (context.editor.current ()->input.kind);
  if (context.original)
    p.sensitivity = capture_sensitivity (context.original->facts);
  return p;
}

panel_content
_build (const panel_context &context, instance_id id, bool quick)
{
  using enum reconstruction;
  auto defaults = _defaults (context);
  const auto kind = context.editor.current ()->input.kind;
  const bool xtrans = kind == input_kind::xtrans;
  typed_panel<demosaic_settings> panel (context, id);
  std::vector<bauhaus::option> options;
  if (xtrans)
    options = { { int (vng), "VNG" },
                { int (markesteijn), _ ("Markesteijn 1-pass") },
                { int (markesteijn3), _ ("Markesteijn 3-pass") },
                { int (fdc), _ ("frequency domain chroma") },
                { int (markesteijn_dual), _ ("Markesteijn 3-pass (dual)") } };
  else if (kind == input_kind::four_color)
    options = { { int (vng4), "VNG4" } };
  else if (kind == input_kind::bayer)
    options = { { int (ppg), "PPG" },
                { int (amaze), "AMaZE" },
                { int (vng4), "VNG4" },
                { int (rcd), "RCD" },
                { int (lmmse), "LMMSE" },
                { int (rcd_dual), _ ("RCD (dual)") },
                { int (amaze_dual), _ ("AMaZE (dual)") } };
  options.push_back ({ int (monochrome), _ ("passthrough (monochrome)") });
  if (kind != input_kind::monochrome)
    options.push_back ({ int (photosites), _ ("photosite color") });
  panel.choose (_ ("method"), &demosaic_settings::method, options);
  if (quick)
    return panel.content ();

  const std::vector<bauhaus::option> toggle{ { 0, _ ("off") },
                                             { 1, _ ("on") } };
  const auto correct = [&]
    {
      if (context.original && context.original->facts.post_gain)
        panel.choose (_ ("DNG gain map"), &demosaic_settings::gain_map,
                      toggle);
    };
  if (kind == input_kind::four_color || kind == input_kind::monochrome)
    {
      correct ();
      return panel.content ();
    }

  GtkWidget *greens = nullptr, *threshold = nullptr, *refine = nullptr,
            *iso = nullptr;
  if (xtrans)
    iso = panel.slider ("fdc_iso", &demosaic_settings::fdc_iso);
  else
    {
      greens = panel.choose (_ ("match greens"), &demosaic_settings::greens,
                             { { 0, _ ("disabled") },
                               { 1, _ ("local average") },
                               { 2, _ ("full average") },
                               { 3, _ ("full and local average") } });
      threshold = panel.slider ("median", &demosaic_settings::median);
      refine = panel.choose (_ ("LMMSE refine"), &demosaic_settings::refine,
                             { { 0, _ ("basic") },
                               { 1, _ ("median") },
                               { 2, _ ("3x median") },
                               { 3, _ ("refine and medians") },
                               { 4, _ ("2x refine and medians") } });
    }
  auto *dual
      = panel.slider ("dual_threshold", &demosaic_settings::dual_threshold);
  auto *smooth = panel.slider ("smooth", &demosaic_settings::smooth);
  auto *sharpen = panel.choose (_ ("capture sharpening"),
                                &demosaic_settings::sharpen, toggle);
  auto *radius = panel.slider ("radius", &demosaic_settings::radius);
  auto *sensitivity = panel.slider (
      "sensitivity", &demosaic_settings::sensitivity, defaults.sensitivity);
  auto *boost = panel.slider ("boost", &demosaic_settings::boost);
  auto *center = panel.slider ("center", &demosaic_settings::center);
  auto *iterations
      = panel.slider ("iterations", &demosaic_settings::iterations);
  correct ();
  return panel.content (
      [=] (const demosaic_settings &p)
        {
          const bool color = !p.passthrough ();
          const bool active = color && p.sharpen;
          if (greens)
            gtk_widget_set_sensitive (greens, color);
          if (threshold)
            gtk_widget_set_sensitive (threshold, p.method == ppg);
          if (refine)
            gtk_widget_set_sensitive (refine, p.method == lmmse);
          if (iso)
            gtk_widget_set_sensitive (iso, p.method == fdc);
          gtk_widget_set_sensitive (dual, p.dual ());
          gtk_widget_set_sensitive (smooth, color && !p.dual ());
          gtk_widget_set_sensitive (sharpen, color);
          gtk_widget_set_sensitive (radius, active);
          gtk_widget_set_sensitive (sensitivity, active && p.radius > 0);
          gtk_widget_set_sensitive (boost, active);
          gtk_widget_set_sensitive (center, active && p.boost > 0);
          gtk_widget_set_sensitive (iterations, active);
        });
}
}

panel_content
demosaic_panel (const panel_context &context, instance_id id)
{
  return _build (context, id, false);
}

panel_content
demosaic_quick (const panel_context &context, instance_id id)
{
  return _build (context, id, true);
}
}
