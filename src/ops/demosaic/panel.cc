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
    iso = panel.slider (_ ("FDC crossover ISO"), &demosaic_settings::fdc_iso,
                        { 0, 10000000, 100, 1600, 0, 0, 12800 });
  else
    {
      greens = panel.choose (_ ("match greens"), &demosaic_settings::greens,
                             { { 0, _ ("disabled") },
                               { 1, _ ("local average") },
                               { 2, _ ("full average") },
                               { 3, _ ("full and local average") } });
      threshold
          = panel.slider (_ ("edge threshold"), &demosaic_settings::median,
                          { 0, 1, .001, 0, 3 });
      refine = panel.choose (_ ("LMMSE refine"), &demosaic_settings::refine,
                             { { 0, _ ("basic") },
                               { 1, _ ("median") },
                               { 2, _ ("3x median") },
                               { 3, _ ("refine and medians") },
                               { 4, _ ("2x refine and medians") } });
    }
  auto *dual
      = panel.slider (_ ("dual threshold"), &demosaic_settings::dual_threshold,
                      { 0, 1, .01, .2, 2 });
  auto *smooth = panel.slider (_ ("color smoothing"),
                               &demosaic_settings::smooth, { 0, 5, 1, 0, 0 });
  auto *sharpen = panel.choose (_ ("capture sharpening"),
                                &demosaic_settings::sharpen, toggle);
  auto *radius
      = panel.slider (_ ("radius (0 for automatic)"),
                      &demosaic_settings::radius, { 0, 1.5, .01, .5, 2 });
  auto *sensitivity = panel.slider (_ ("contrast sensitivity"),
                                    &demosaic_settings::sensitivity,
                                    { 0, 1, .01, defaults.sensitivity, 3 });
  auto *boost = panel.slider (_ ("corner boost"), &demosaic_settings::boost,
                              { 0, 1.5, .01, 0, 2 });
  auto *center = panel.slider (_ ("sharp center"), &demosaic_settings::center,
                               { 0, 1, .01, 0, 2 });
  auto *iterations = panel.slider (
      _ ("iterations"), &demosaic_settings::iterations, { 1, 25, 1, 8, 0 });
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
