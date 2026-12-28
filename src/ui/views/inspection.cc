/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/inspection.hpp"
#include "ui/bauhaus/controls.h"
#include "ui/gui/guides.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
action_spec
_zoom (const char *name, const char *label, accelerator shortcut,
       void (*change) (GtkWidget *))
{
  return { name,
           label,
           [change] (const action_call &call)
             {
               if (auto *canvas = call.host.editor ()->canvas ())
                 change (canvas);
             },
           { "darkroom" },
           { shortcut } };
}

void
_apply (desk &host)
{
  if (auto *room = host.editor ())
    room->configure_inspection ();
}

GtkWidget *
_assessment_options (desk &d)
{
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  for (const auto *key : { &inspection::border, &inspection::white })
    {
      auto *slider = bauhaus::slider (
          _ (key->label),
          { .min = 100 * key->minimum,
            .max = 100 * key->maximum,
            .step = 5,
            .reset = 100 * key->initial,
            .digits = 0,
            .suffix = "%" },
          100 * d.settings ().get (*key),
          [&d, key] (drag_phase phase, double value)
            {
              if (phase == drag_phase::update || phase == drag_phase::cancel)
                {
                  d.settings ().set (*key, value / 100);
                  _apply (d);
                }
            });
      gtk_box_append (body, slider);
    }
  return GTK_WIDGET (body);
}

void
_warning (desk &d, const setting<bool> &key, bool enabled)
{
  d.settings ().set (key, enabled);
  _apply (d);
  d.changed ();
}

GtkWidget *
_warning_options (desk &d, bool raw)
{
  using namespace inspection;
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 2));
  const auto &enabled = raw ? sensor : gamut;
  const auto choose = [&] (const setting<int> &key,
                           std::vector<std::string> names, const char *tip)
    {
      std::vector<bauhaus::option> options;
      for (const auto &name : names)
        options.push_back ({ int (options.size ()), name });
      auto *control = bauhaus::chooser (
          _ (key.label), options, d.settings ().get (key),
          [&d, &key, &enabled] (int value)
            {
              d.settings ().set (key, value);
              _warning (d, enabled, true);
            },
          key.initial);
      gtk_widget_set_tooltip_text (control, tip);
      gtk_box_append (box, control);
    };
  const auto limit = [&] (const setting<double> &key, double step, int digits,
                          const char *suffix, const char *tip)
    {
      auto *control = bauhaus::slider (
          _ (key.label),
          { .min = key.minimum,
            .max = key.maximum,
            .step = step,
            .reset = key.initial,
            .digits = unsigned (digits),
            .suffix = suffix },
          d.settings ().get (key),
          [&d, &key, &enabled] (drag_phase phase, double value)
            {
              if (phase == drag_phase::update || phase == drag_phase::cancel)
                {
                  d.settings ().set (key, value);
                  _warning (d, enabled, true);
                }
            });
      gtk_widget_set_tooltip_text (control, tip);
      gtk_box_append (box, control);
    };
  if (raw)
    {
      choose (raw_mode,
              { _ ("mark with CFA color"), _ ("mark with solid color"),
                _ ("false color") },
              _ ("select how to mark the clipped pixels"));
      choose (raw_scheme,
              { C_ ("solidcolor", "red"), C_ ("solidcolor", "green"),
                C_ ("solidcolor", "blue"), C_ ("solidcolor", "black") },
              _ ("select the solid color to indicate overexposure.\n"
                 "will only be used if mode = mark with solid color"));
      limit (inspection::threshold, .01, 3, "",
             _ ("threshold of what shall be considered overexposed\n"
                "1.0 - white level\n0.0 - black level"));
    }
  else
    {
      choose (scheme,
              { _ ("black, white & gray"), _ ("red, blue & cyan"),
                _ ("purple, green & orange") },
              _ ("colors for too bright, too dark and too saturated"));
      limit (lower, 1, 2, _ (" EV"),
             _ ("clipping threshold for the black point,\n"
                "in EV, relatively to white (0 EV).\n"
                "8 bits sRGB clips blacks at -12.69 EV,\n"
                "8 bits Adobe RGB clips blacks at -19.79 EV,\n"
                "16 bits sRGB clips blacks at -20.69 EV,\n"
                "typical fine-art mat prints produce black at -5.30 EV,\n"
                "typical color glossy prints produce black at -8.00 EV,\n"
                "typical B&W glossy prints produce black at -9.00 EV."));
      /* xgettext:no-c-format */
      limit (upper, .1, 2, "%",
             _ ("clipping threshold for the white point.\n"
                "100% is peak medium luminance."));
    }
  return GTK_WIDGET (box);
}

action_spec
_warning_action (bool raw)
{
  const auto &enabled = raw ? inspection::sensor : inspection::gamut;
  return {
    raw ? "rawoverexposed" : "overexposed",
    raw ? N_ ("toggle raw overexposed indication\nright-click for options")
        : N_ ("toggle gamut warning\nright-click for options"),
    [&enabled] (const action_call &c)
      { _warning (c.host, enabled, !c.host.settings ().get (enabled)); },
    { "darkroom" },
    raw ? std::vector<accelerator>{ { GDK_KEY_o, GDK_SHIFT_MASK } }
        : std::vector<accelerator>{ { GDK_KEY_o },
                                    { GDK_KEY_g, GDK_CONTROL_MASK } },
    action_place::footer_end,
    raw ? 65 : 66,
    {},
    [&enabled] (desk &d) { return d.settings ().get (enabled); },
    [raw] (const paint_context &ctx)
      {
        cairo_move_to (ctx.cr, .06, .06);
        cairo_line_to (ctx.cr, .94, .06);
        cairo_line_to (ctx.cr, .06, .94);
        cairo_close_path (ctx.cr);
        if (raw)
          cairo_stroke (ctx.cr);
        else
          cairo_fill (ctx.cr);
        cairo_move_to (ctx.cr, .94, .94);
        cairo_line_to (ctx.cr, .94, .2);
        cairo_line_to (ctx.cr, .2, .94);
        cairo_close_path (ctx.cr);
        cairo_stroke (ctx.cr);
      },
    [raw] (desk &d) { return _warning_options (d, raw); }
  };
}

void
_redraw (desk &d)
{
  if (auto *room = d.editor ())
    if (auto *canvas = room->canvas ())
      gtk_widget_queue_draw (canvas);
}

void
_bypass (desk &d, bool enabled)
{
  if (auto *room = d.editor ())
    if (auto *canvas = room->canvas ())
      bypass_canvas (canvas, enabled);
}
}

namespace parts
{
extern const part inspection_controls{
  .panels
  = { { .name = "image_infos",
        .label = N_ ("image information line"),
        .views = { "darkroom" },
        .side = panel_side::bottom_toolbar,
        .position = 0,
        .build = [] (desk &d)
          { return panel_instance{ d.editor ()->information_line () }; },
        .heading = false },
      { .name = "snapshots",
        .label = N_ ("snapshots"),
        .views = { "darkroom" },
        .side = panel_side::left,
        .position = 5,
        .build
        = [] (desk &d) { return panel_instance{ d.editor ()->snapshots () }; },
        .expanded = false,
        .help = "module-reference/utility-modules/darkroom/snapshots/" },
      { .name = "colorpicker",
        .label = N_ ("color picker"),
        .views = { "darkroom" },
        .side = panel_side::left,
        .position = 14,
        .build = [] (desk &d)
          { return panel_instance{ d.editor ()->color_picker () }; },
        .expanded = false,
        .help = "module-reference/utility-modules/darkroom/color-picker/" } },
  .actions
  = { { "second_pin",
        N_ ("toggle pinned state in second window"),
        [] (const action_call &c) { c.host.editor ()->toggle_pin (); },
        { "darkroom" } },
      { "take_snapshot",
        N_ ("take snapshot"),
        [] (const action_call &c) { c.host.editor ()->take_snapshot (); },
        { "darkroom" } },
      _warning_action (true),
      _warning_action (false),
      _zoom ("zoom_closeup", N_ ("zoom close-up"), { GDK_KEY_1, GDK_ALT_MASK },
             [] (GtkWidget *canvas)
               {
                 const double unit = gtk_widget_get_scale_factor (canvas);
                 const auto zoom = canvas_magnification (canvas);
                 set_magnification (
                     canvas, { zoom_mode::fixed, zoom.mode == zoom_mode::fixed
                                                         && zoom.scale == unit
                                                     ? 2 * unit
                                                     : unit });
               }),
      _zoom ("fill", N_ ("fill"), { GDK_KEY_2, GDK_ALT_MASK },
             [] (GtkWidget *canvas)
               { set_magnification (canvas, { zoom_mode::fill }); }),
      _zoom ("zoom_in", N_ ("zoom in"), { GDK_KEY_plus, GDK_CONTROL_MASK },
             [] (GtkWidget *canvas) { scroll_canvas (canvas, true, false); }),
      _zoom ("zoom_out", N_ ("zoom out"), { GDK_KEY_minus, GDK_CONTROL_MASK },
             [] (GtkWidget *canvas) { scroll_canvas (canvas, false, false); }),
      _zoom ("move/left", N_ ("move left"), { GDK_KEY_Left },
             [] (GtkWidget *canvas) { move_canvas (canvas, -.2, 0); }),
      _zoom ("move/right", N_ ("move right"), { GDK_KEY_Right },
             [] (GtkWidget *canvas) { move_canvas (canvas, .2, 0); }),
      _zoom ("move/up", N_ ("move up"), { GDK_KEY_Up },
             [] (GtkWidget *canvas) { move_canvas (canvas, 0, -.2); }),
      _zoom ("move/down", N_ ("move down"), { GDK_KEY_Down },
             [] (GtkWidget *canvas) { move_canvas (canvas, 0, .2); }),
      { .name = "force_pan",
        .label = N_ ("force pan/zoom/rotate with mouse"),
        .run = [] (const action_call &c) { _bypass (c.host, true); },
        .views = { "darkroom" },
        .keys = { { GDK_KEY_a } },
        .release = [] (desk &d) { _bypass (d, false); } },
      { "guides",
        N_ ("toggle guide lines\nright-click for options"),
        [] (const action_call &c)
          {
            auto &s = c.host.settings ();
            s.set (show_guides, !s.get (show_guides));
            _redraw (c.host);
          },
        { "darkroom" },
        { { GDK_KEY_g } },
        action_place::footer_end,
        67,
        {},
        [] (desk &d) { return d.settings ().get (show_guides); },
        [] (const paint_context &ctx)
          {
            cairo_rectangle (ctx.cr, .04, .04, .92, .92);
            for (double t : { .35, .65 })
              {
                cairo_move_to (ctx.cr, t, 0);
                cairo_line_to (ctx.cr, t, 1);
                cairo_move_to (ctx.cr, 0, t);
                cairo_line_to (ctx.cr, 1, t);
              }
            cairo_stroke (ctx.cr);
          },
        [] (desk &d)
          {
            return guide_options (
                d.settings (), [&d] { _redraw (d); },
                [window = gtk::weak (d.window ())] { return bool (window); });
          } },
      { "cycle_overlay_color",
        N_ ("cycle overlay colors"),
        [] (const action_call &c)
          {
            auto &s = c.host.settings ();
            s.set (guide_color,
                   (s.get (guide_color) + 1) % (guide_color.maximum + 1));
            _redraw (c.host);
          },
        { "darkroom" },
        { { GDK_KEY_o, GDK_CONTROL_MASK } } },
      { "color_assessment",
        N_ ("toggle color assessment conditions\nright-click for options"),
        [] (const action_call &c)
          {
            auto &s = c.host.settings ();
            s.set (inspection::assess, !s.get (inspection::assess));
            _apply (c.host);
          },
        { "darkroom" },
        { { GDK_KEY_b, GDK_CONTROL_MASK } },
        action_place::footer_end,
        64,
        {},
        [] (desk &d) { return d.settings ().get (inspection::assess); },
        [] (const paint_context &ctx)
          {
            cairo_arc (ctx.cr, .5, .35, .31, 0, 2 * G_PI);
            cairo_move_to (ctx.cr, .34, .8);
            cairo_line_to (ctx.cr, .66, .8);
            cairo_move_to (ctx.cr, .41, .95);
            cairo_line_to (ctx.cr, .59, .95);
            cairo_stroke (ctx.cr);
          },
        _assessment_options } },
  .settings
  = { { "inspection",
        N_ ("darkroom"),
        { &inspection::margin, &inspection::cycle, &show_guide_controls,
          &inspection::info_pattern, &inspection::info_position },
        _apply } }
};
}
}
