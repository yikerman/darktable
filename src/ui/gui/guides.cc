/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/guides.hpp"
#include "ui/bauhaus/controls.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt
{
using std::numbers::pi;

std::span<const char *const>
guide_names ()
{
  static constexpr const char *names[]{ N_ ("grid"),
                                        N_ ("rules of thirds"),
                                        N_ ("metering"),
                                        N_ ("perspective"),
                                        N_ ("diagonal method"),
                                        N_ ("harmonious triangles"),
                                        N_ ("golden sections"),
                                        N_ ("golden spiral"),
                                        N_ ("golden spiral sections"),
                                        N_ ("golden mean (all guides)") };
  return names;
}

const setting<bool> show_guides{ "guides/darkroom/global", "show",
                                 N_ ("show guides") };
const setting<bool> show_guide_controls{
  "plugins/darkroom", "show_guides_in_ui",
  N_ ("show the guides widget in modules UI"), true
};
const setting<int> guide_type{ "guides/darkroom/global",
                               "guide",
                               N_ ("type"),
                               int (guide_kind::thirds),
                               int (guide_kind::grid),
                               int (guide_kind::golden_mean) };
const setting<int> guide_horizontal{
  "guides/darkroom/global", "grid_nbh", N_ ("horizontal lines"), 3, 0, 12
};
const setting<int> guide_vertical{
  "guides/darkroom/global", "grid_nbv", N_ ("vertical lines"), 3, 0, 12
};
const setting<int> guide_subdivisions{
  "guides/darkroom/global", "grid_subdiv", N_ ("subdivisions"), 3, 0, 10
};
const setting<int> guide_color{
  "darkroom/ui", "overlay_color", N_ ("overlay color"), 0, 0, 5
};
const setting<double> guide_contrast{
  "darkroom/ui", "overlay_contrast", N_ ("contrast"), .5, 0, 1
};
const std::array<setting<int>, 5> guide_flips{ {
    { "guides/darkroom/global", "triangles_flip", N_ ("flip"), 0, 0, 3 },
    { "guides/darkroom/global", "golden_sections_flip", N_ ("flip"), 0, 0, 3 },
    { "guides/darkroom/global", "golden_spiral_flip", N_ ("flip"), 0, 0, 3 },
    { "guides/darkroom/global", "golden_spiral_sections_flip", N_ ("flip"), 0,
      0, 3 },
    { "guides/darkroom/global", "golden_mean_flip", N_ ("flip"), 0, 0, 3 },
} };

namespace
{
constexpr const char *flip_names[]{ N_ ("none"), N_ ("horizontally"),
                                    N_ ("vertically"), N_ ("both") };
constexpr const char *color_names[]{
  N_ ("gray"),   N_ ("red"),  N_ ("green"),
  N_ ("yellow"), N_ ("cyan"), N_ ("magenta")
};

const setting<int> *
flip_setting (guide_kind kind)
{
  if (kind < guide_kind::triangles)
    return nullptr;
  return &guide_flips[int (kind) - int (guide_kind::triangles)];
}

std::vector<bauhaus::option>
options (std::span<const char *const> names)
{
  std::vector<bauhaus::option> items;
  for (const auto *name : names)
    items.push_back ({ int (items.size ()), _ (name) });
  return items;
}
}

guide_settings
current_guides (const settings_store &settings)
{
  const auto kind = guide_kind (settings.get (guide_type));
  const auto *key = flip_setting (kind);
  const int flip = key ? settings.get (*key) : 0;
  return { kind,
           (flip & 1) != 0,
           (flip & 2) != 0,
           settings.get (guide_horizontal),
           settings.get (guide_vertical),
           settings.get (guide_subdivisions) };
}

overlay_color
current_guide_color (const settings_store &settings)
{
  constexpr overlay_color palette[]{ { 1, 1, 1 }, { 1, 0, 0 }, { 0, 1, 0 },
                                     { 1, 1, 0 }, { 0, 1, 1 }, { 1, 0, 1 } };
  auto color = palette[settings.get (guide_color)];
  color.contrast = settings.get (guide_contrast);
  return color;
}

GtkWidget *
guide_options (settings_store &settings, std::function<void ()> redraw,
               std::function<bool ()> active)
{
  const auto bound
      = [active = std::move (active)] { return !active || active (); };
  const auto write = [&settings, redraw = std::move (redraw),
                      bound] (const auto &key, auto value)
    {
      if (bound ())
        {
          settings.set (key, value);
          if (redraw)
            redraw ();
        }
    };
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_widget_set_size_request (GTK_WIDGET (box), 230, -1);
  auto *title = gtk_label_new (_ ("global guide overlay settings"));
  gtk_widget_add_css_class (title, "heading");
  gtk_box_append (box, title);
  auto *grid = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_box_append (box, GTK_WIDGET (grid));
  const auto slider
      = [&settings, write] (GtkBox *parent, const auto &key, double step,
                            unsigned digits, const char *tooltip)
    {
      using value_type = std::decay_t<decltype (key.initial)>;
      const auto *setting = &key;
      auto *control = bauhaus::slider (
          _ (key.label),
          { double (key.minimum), double (key.maximum), step,
            double (key.initial), digits },
          settings.get (key),
          [write, setting] (drag_phase phase, double value)
            {
              if (phase == drag_phase::update || phase == drag_phase::cancel)
                write (*setting, value_type (value));
            });
      gtk_widget_set_tooltip_text (control, tooltip);
      gtk_box_append (parent, control);
      return control;
    };
  auto *horizontal = slider (grid, guide_horizontal, 1, 0,
                             _ ("number of horizontal guide lines"));
  auto *vertical = slider (grid, guide_vertical, 1, 0,
                           _ ("number of vertical guide lines"));
  auto *subdivisions
      = slider (grid, guide_subdivisions, 1, 0,
                _ ("number of subdivisions per grid rectangle"));
  auto *flip = bauhaus::chooser (
      _ ("flip"), options (flip_names), 0,
      [&settings, write, bound] (int value)
        {
          if (bound ())
            if (const auto *key
                = flip_setting (guide_kind (settings.get (guide_type))))
              write (*key, value);
        },
      0);
  gtk_widget_set_tooltip_text (flip, _ ("flip guides"));
  gtk_box_append (box, flip);
  const auto refresh_kind = [&settings, grid, flip]
    {
      const auto kind = guide_kind (settings.get (guide_type));
      gtk_widget_set_visible (GTK_WIDGET (grid), kind == guide_kind::grid);
      const auto *key = flip_setting (kind);
      gtk_widget_set_visible (flip, key != nullptr);
      if (key)
        bauhaus::set_choice (flip, settings.get (*key));
    };
  auto *type = bauhaus::chooser (
      _ (guide_type.label), options (guide_names ()),
      settings.get (guide_type),
      [write, refresh_kind, bound] (int value)
        {
          if (bound ())
            {
              write (guide_type, value);
              refresh_kind ();
            }
        },
      guide_type.initial);
  gtk_widget_set_tooltip_text (type, _ ("setup guide lines"));
  gtk_box_append (box, type);
  gtk_box_append (box, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
  auto *color = bauhaus::chooser (
      _ (guide_color.label), options (color_names), settings.get (guide_color),
      [write] (int value) { write (guide_color, value); },
      guide_color.initial);
  gtk_widget_set_tooltip_text (color, _ ("set overlay color"));
  gtk_box_append (box, color);
  auto *contrast = slider (box, guide_contrast, .005, 3,
                           _ ("set the contrast between the lightest and "
                              "darkest part of the guide overlays"));
  refresh_kind ();
  gtk::on (
      box, "map",
      [&settings, bound, refresh_kind, type, horizontal, vertical,
       subdivisions, color, contrast]
        {
          if (bound ())
            {
              bauhaus::set_choice (type, settings.get (guide_type));
              bauhaus::set_choice (color, settings.get (guide_color));
              bauhaus::set_value (contrast, settings.get (guide_contrast));
              bauhaus::set_value (horizontal, settings.get (guide_horizontal));
              bauhaus::set_value (vertical, settings.get (guide_vertical));
              bauhaus::set_value (subdivisions,
                                  settings.get (guide_subdivisions));
              refresh_kind ();
            }
        });
  return GTK_WIDGET (box);
}

const setting<bool> *
guide_autoshow (std::string_view operation)
{
  static const std::array<setting<bool>, 5> keys{ {
      { "guides/darkroom/ashift", "autoshow", N_ ("show guides") },
      { "guides/darkroom/borders", "autoshow", N_ ("show guides") },
      { "guides/darkroom/crop", "autoshow", N_ ("show guides") },
      { "guides/darkroom/flip", "autoshow", N_ ("show guides") },
      { "guides/darkroom/lens", "autoshow", N_ ("show guides") },
  } };
  for (const auto &key : keys)
    {
      const std::string_view group = key.group;
      if (group.substr (group.rfind ('/') + 1) == operation)
        return &key;
    }
  return nullptr;
}

bool
guides_visible (const settings_store &settings, std::string_view operation)
{
  const auto *key = guide_autoshow (operation);
  return settings.get (show_guides) || (key && settings.get (*key));
}

void
guide_controls::refresh (const settings_store &settings) const
{
  gtk_check_button_set_active (toggle, settings.get (*key));
  gtk_widget_set_visible (widget, settings.get (show_guide_controls));
}

void
paint_guide_grid (const paint_context &ctx)
{
  auto *cr = ctx.cr;
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_arc (cr, .9, .1, .1, -pi / 2, 0);
  cairo_arc (cr, .9, .9, .1, 0, pi / 2);
  cairo_arc (cr, .1, .9, .1, pi / 2, pi);
  cairo_arc (cr, .1, .1, .1, pi, 1.5 * pi);
  cairo_close_path (cr);
  for (const double t : { .35, .65 })
    {
      cairo_move_to (cr, t, .15);
      cairo_line_to (cr, t, .85);
      cairo_move_to (cr, .15, t);
      cairo_line_to (cr, .85, t);
    }
  cairo_stroke (cr);
}

guide_controls
module_guide_controls (settings_store &settings, const setting<bool> &key,
                       std::function<void ()> redraw,
                       std::function<bool ()> active)
{
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  auto *toggle
      = GTK_CHECK_BUTTON (gtk_check_button_new_with_label (_ (key.label)));
  gtk_widget_set_hexpand (GTK_WIDGET (toggle), true);
  gtk_widget_set_tooltip_text (
      GTK_WIDGET (toggle),
      _ ("show guide overlay when this module has focus"));
  gtk_box_append (box, GTK_WIDGET (toggle));
  gtk::on (toggle, "toggled",
           [&settings, &key, redraw, active] (GtkCheckButton *button)
             {
               const bool on = gtk_check_button_get_active (button);
               if (active () && settings.get (key) != on)
                 {
                   settings.set (key, on);
                   if (redraw)
                     redraw ();
                 }
             });
  auto *menu = GTK_MENU_BUTTON (gtk_menu_button_new ());
  gtk_menu_button_set_has_frame (menu, false);
  gtk_menu_button_set_child (
      menu, drawing_area (nullptr, 22, 22,
                          [] (const paint_context &ctx)
                            {
                              const double size
                                  = std::min (ctx.width, ctx.height) - 2;
                              cairo_translate (ctx.cr, (ctx.width - size) / 2,
                                               (ctx.height - size) / 2);
                              cairo_scale (ctx.cr, size, size);
                              cairo_set_line_width (ctx.cr, 1.2 / size);
                              paint_guide_grid (ctx);
                            }));
  gtk_accessible_update_property (GTK_ACCESSIBLE (menu),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ ("global guide overlay settings"), -1);
  gtk_widget_set_tooltip_text (
      GTK_WIDGET (menu),
      _ ("change global guide settings\nnote that these settings are applied "
         "globally "
         "and will impact any module that shows guide overlays"));
  auto *popover = GTK_POPOVER (gtk_popover_new ());
  gtk_popover_set_child (popover, guide_options (settings, std::move (redraw),
                                                 std::move (active)));
  gtk_menu_button_set_popover (menu, GTK_WIDGET (popover));
  gtk_box_append (box, GTK_WIDGET (menu));
  const guide_controls controls{ GTK_WIDGET (box), toggle, &key };
  controls.refresh (settings);
  return controls;
}

static void
_grid (guide_shape &s, const guide_settings &g, double w, double h)
{
  const auto lines = [&] (int count, auto add)
    {
      const int cells = 1 + g.subdivisions, n = (1 + count) * cells;
      for (int i = 1; i < n; ++i)
        add (i % cells ? s.minor : s.lines, double (i) / n);
    };
  lines (g.horizontal, [&] (auto &to, double at)
           { to.push_back ({ 0, at * h, w, at * h }); });
  lines (g.vertical, [&] (auto &to, double at)
           { to.push_back ({ at * w, 0, at * w, h }); });
}

static void
_metering (guide_shape &s, double w, double h)
{
  const double size = .02 * std::min (w, h);
  // every fourth tick is longer, every twelfth longest, and the middle one
  // crosses the picture
  const auto reach = [size] (int from_middle, double half)
    {
      return !from_middle            ? half
             : from_middle % 12 == 0 ? 2.25 * size
             : from_middle % 4 == 0  ? 1.5 * size
                                     : size;
    };
  for (int i = -24; i <= 24; ++i)
    {
      const double x = w * (i + 24) / 48, r = reach (i, h / 2);
      s.lines.push_back ({ x, h / 2 - r, x, h / 2 + r });
    }
  for (int i = -16; i <= 16; ++i)
    {
      const double y = h * (i + 16) / 32, r = reach (i, w / 2);
      s.lines.push_back ({ w / 2 - r, y, w / 2 + r, y });
    }
  for (const int i : { 1, 2, 4, 5 })
    for (const int j : { 1, 2, 4, 5 })
      {
        const double x = w * i / 6, y = h * j / 6, r = size / 2;
        s.lines.push_back ({ x - r, y, x + r, y });
        s.lines.push_back ({ x, y - r, x, y + r });
      }
}

static void
_golden (guide_shape &s, guide_kind kind, double w, double h)
{
  struct box
  {
    double x, y, width, height;
    double
    right () const
    {
      return x + width;
    }
    double
    bottom () const
    {
      return y + height;
    }
  };
  constexpr double part = 1 / std::numbers::phi;
  const bool all = kind == guide_kind::golden_mean;
  if (all || kind == guide_kind::golden_sections)
    for (const double at : { part, 1 - part })
      {
        s.lines.push_back ({ 0, at * h, w, at * h });
        s.lines.push_back ({ at * w, 0, at * w, h });
      }
  if (kind == guide_kind::golden_sections)
    return;

  // each box is the golden part of what the previous ones leave
  const box a{ 0, 0, part * w, h };
  const box b{ a.right (), h - part * h, w - a.width, part * h };
  const box c{ w - part * b.width, 0, part * b.width, h - b.height };
  const box d{ b.x, 0, c.x - b.x, part * c.height };
  const box e{ d.x, d.bottom (), part * d.width, c.height - d.height };
  const box f{ e.right (), e.bottom () - part * e.height, c.x - e.right (),
               part * e.height };
  const box g{ f.right () - part * f.width, d.bottom (), part * f.width,
               e.height - f.height };
  if (all || kind == guide_kind::golden_spiral_sections)
    s.lines.insert (s.lines.end (),
                    { { a.right (), 0, a.right (), h },
                      { b.x, b.y, b.right (), b.y },
                      { c.x, c.y, c.x, c.bottom () },
                      { d.x, d.bottom (), d.right (), d.bottom () },
                      { e.right (), e.y, e.right (), e.bottom () },
                      { f.x, f.y, f.right (), f.y },
                      { g.x, g.y, g.x, g.bottom () } });
  if (all || kind == guide_kind::golden_spiral)
    s.arcs = { { a.right (), a.y, a.width, a.height, pi / 2, pi },
               { b.x, b.y, b.width, b.height, 0, pi / 2 },
               { c.x, c.bottom (), c.width, c.height, 1.5 * pi, 2 * pi },
               { d.right (), d.bottom (), d.width, d.height, pi, 1.5 * pi },
               { e.right (), e.y, e.width, e.height, pi / 2, pi },
               { f.x, f.y, f.width, f.height, 0, pi / 2 },
               { g.x, g.bottom (), g.width, g.height, 1.5 * pi, 2 * pi },
               { g.x, g.bottom (), f.width - g.width, g.height, 7 * pi / 6,
                 1.5 * pi } };
}

guide_shape
guide_geometry (const guide_settings &guide, double w, double h)
{
  guide_shape s;
  switch (guide.kind)
    {
    case guide_kind::grid:
      _grid (s, guide, w, h);
      break;
    case guide_kind::thirds:
      for (const double at : { 1. / 3, 2. / 3 })
        {
          s.lines.push_back ({ at * w, 0, at * w, h });
          s.lines.push_back ({ 0, at * h, w, at * h });
        }
      break;
    case guide_kind::metering:
      _metering (s, w, h);
      break;
    case guide_kind::perspective:
      for (int i = 0; i < 8; ++i)
        {
          const double reach = std::hypot (w, h) / 2,
                       x = reach * std::cos (i * pi / 8),
                       y = reach * std::sin (i * pi / 8);
          s.lines.push_back ({ w / 2 - x, h / 2 - y, w / 2 + x, h / 2 + y });
        }
      break;
    case guide_kind::diagonal:
      {
        // the bisectors of the four corners
        const double r = std::min (w, h);
        s.lines = { { 0, 0, r, r },
                    { w, 0, w - r, r },
                    { 0, h, r, h - r },
                    { w, h, w - r, h - r } };
        break;
      }
    case guide_kind::triangles:
      // one diagonal and its perpendiculars through the other corners
      s.lines = { { 0, 0, w, h },
                  { 0, h, h * h / w, 0 },
                  { w, 0, w - h * h / w, h } };
      break;
    default:
      _golden (s, guide.kind, w, h);
    }

  for (auto *lines : { &s.lines, &s.minor })
    for (auto &l : *lines)
      {
        if (guide.flip_x)
          {
            l.x0 = w - l.x0;
            l.x1 = w - l.x1;
          }
        if (guide.flip_y)
          {
            l.y0 = h - l.y0;
            l.y1 = h - l.y1;
          }
      }
  for (auto &a : s.arcs)
    {
      if (guide.flip_x)
        a = { w - a.x, a.y, a.rx, a.ry, pi - a.to, pi - a.from };
      if (guide.flip_y)
        a = { a.x, h - a.y, a.rx, a.ry, -a.to, -a.from };
    }
  return s;
}

void
overlay_color::set (cairo_t *cr, bool bright, double alpha) const
{
  const double value = bright ? .5 + .5 * contrast : .5 - .5 * contrast;
  cairo_set_source_rgba (cr, red * value, green * value, blue * value, alpha);
}

void
draw_guides (cairo_t *cr, const guide_settings &guide, double x, double y,
             double width, double height, const overlay_color &color)
{
  const auto shape = guide_geometry (guide, width, height);
  cairo_save (cr);
  cairo_rectangle (cr, x, y, width, height);
  cairo_clip (cr);
  cairo_translate (cr, x, y);
  cairo_set_line_width (cr, 1);
  const auto trace = [cr] (const guide_line &line)
    {
      cairo_move_to (cr, line.x0, line.y0);
      cairo_line_to (cr, line.x1, line.y1);
    };
  constexpr double dash = 5;
  if (guide.kind == guide_kind::grid)
    {
      const auto grid = [&] (std::span<const guide_line> minor, double alpha)
        {
          for (const bool bright : { false, true })
            {
              cairo_set_dash (cr, &dash, 1, bright ? dash : 0);
              color.set (cr, bright, alpha);
              for (const auto lines :
                   { minor, std::span<const guide_line> (shape.lines) })
                for (const auto &line : lines)
                  {
                    trace (line);
                    cairo_stroke (cr);
                  }
            }
        };
      grid (shape.minor, .3);
      grid ({}, .5);
    }
  else
    {
      for (const auto &line : shape.lines)
        trace (line);
      for (const auto &a : shape.arcs)
        {
          cairo_save (cr);
          cairo_translate (cr, a.x, a.y);
          cairo_scale (cr, a.rx, a.ry);
          cairo_new_sub_path (cr);
          cairo_arc (cr, 0, 0, 1, a.from, a.to);
          cairo_restore (cr);
        }
      cairo_set_dash (cr, nullptr, 0, 0);
      color.set (cr, false, .8);
      cairo_stroke_preserve (cr);
      cairo_set_dash (cr, &dash, 1, 0);
      color.set (cr, true, 1);
      cairo_stroke (cr);
    }
  cairo_restore (cr);
}
}
