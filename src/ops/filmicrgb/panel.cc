/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_filmicrgb_graph_cpu.h"
#include "dt_hl_filmicrgb_pick_cpu.h"
#include "ops/filmicrgb/settings.h"
#include "runtime/analysis.h"
#include "runtime/point.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
filmicrgb_actions ()
{
  static constexpr std::array tabs{
    tab_element ("page/scene", N_ ("scene")),
    tab_element ("page/reconstruct", N_ ("reconstruct")),
    tab_element ("page/look", N_ ("look")),
    tab_element ("page/display", N_ ("display")),
    tab_element ("page/options", N_ ("options"))
  };
  return tabs;
}

namespace
{
using samples = Halide::Runtime::Buffer<float, 2>;

const setting<int> graph_height{ "plugins/darkroom/filmicrgb",
                                 "graphheight",
                                 N_ ("filmic rgb graph height"),
                                 200,
                                 100,
                                 300 };
const setting<int> graph_mode{ "plugins/darkroom/filmicrgb",
                               "graph_view",
                               N_ ("filmic rgb graph view"),
                               0,
                               0,
                               3 };
const setting<bool> graph_labels{ "plugins/darkroom/filmicrgb",
                                  "graph_show_labels",
                                  N_ ("filmic rgb graph labels"), false };

struct graph
{
  settings_store *preferences = nullptr;
  GtkWidget *area = nullptr;
  filmicrgb_settings p{};
  int mode = 0, height = 200;
  bool labels = false, hover = false;
  std::optional<int> resizing{};

  void
  resize (int value)
  {
    height = std::clamp (value, 100, 300);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (area), height);
  }

  void
  click (pointer_sample at, int step)
  {
    gtk_widget_grab_focus (area);
    if (at.x < gtk_widget_get_width (area) - 24)
      return;
    if (at.y >= 24 && at.y < 48)
      mode = step ? (mode + step + 4) % 4 : 0;
    else if (at.y >= 48 && at.y < 72 && step)
      labels = !labels;
    if (preferences)
      {
        preferences->set (graph_mode, mode);
        preferences->set (graph_labels, labels);
      }
    gtk_widget_queue_draw (area);
  }

  void
  bind ()
  {
    gtk_widget_set_focusable (area, true);
    gtk_widget_set_tooltip_text (
        area, _ ("cycle through graph views\nleft-click to cycle forward, "
                 "right-click to cycle backward\ndouble-click to reset to "
                 "look view\nshift+alt+scroll to change height"));
    bind_input (
        area,
        { .drag =
              [this] (drag_phase phase, pointer_sample at)
            {
              if (phase == drag_phase::begin && at.y >= height - 8)
                resizing = height;
              if (!resizing)
                return;
              if (phase == drag_phase::update)
                resize (int (at.y) + 4);
              if (phase == drag_phase::cancel)
                resize (*resizing);
              if (phase == drag_phase::cancel || phase == drag_phase::end)
                {
                  if (phase == drag_phase::end && preferences)
                    preferences->set (graph_height, height);
                  resizing.reset ();
                }
            },
          .motion =
              [this] (pointer_sample)
            {
              hover = true;
              gtk_widget_queue_draw (area);
            },
          .leave =
              [this]
            {
              hover = false;
              gtk_widget_queue_draw (area);
            },
          .secondary = [this] (pointer_sample at) { click (at, -1); },
          .scroll =
              [this] (pointer_sample at, double, double dy)
            {
              constexpr int modifiers = GDK_SHIFT_MASK | GDK_ALT_MASK;
              if ((at.modifiers & modifiers) != modifiers)
                return false;
              resize (height - int (10 * dy));
              if (preferences)
                preferences->set (graph_height, height);
              return true;
            },
          .double_click = [this] (pointer_sample at) { click (at, 0); },
          .press =
              [this] (pointer_sample at)
            {
              click (at, 1);
              return false;
            } });
  }

  static void
  text (cairo_t *cr, double x, double y, const std::string &label,
        double align = .5)
  {
    cairo_text_extents_t ext;
    cairo_text_extents (cr, label.c_str (), &ext);
    cairo_set_source_rgb (cr, .96, .96, .96);
    cairo_move_to (cr, x - align * ext.width, y);
    cairo_show_text (cr, label.c_str ());
  }

  void
  ranges (const paint_context &ctx, const samples &values) const
  {
    auto *cr = ctx.cr;
    const double up = ctx.height / 3. + 11, down = 2 * ctx.height / 3. + 11;
    constexpr double half = 5.5, margin = 22;
    const double from = down - half, to = up + half;
    double left = margin;
    cairo_set_line_width (cr, 1);
    if (labels)
      {
        const auto caption = [&] (double y, const char *title,
                                  const char *axis, double baseline)
          {
            cairo_text_extents_t size;
            cairo_text_extents (cr, title, &size);
            text (cr, 0, y + 4, title, 0);
            text (cr, size.width / 2, baseline, axis);
            return size.width;
          };
        const double display = caption (up, _ ("display"), _ ("(%)"), up - 21);
        const double scene
            = caption (down, _ ("scene"), _ ("(EV)"), down + 31);
        left = std::max (display, scene) + 4;
        const double arrow = std::min (display, scene) / 2;
        cairo_move_to (cr, arrow, down - 11);
        cairo_line_to (cr, arrow, up + 15);
        cairo_rel_line_to (cr, -3, 8);
        cairo_move_to (cr, arrow, up + 15);
        cairo_rel_line_to (cr, 3, 8);
        cairo_stroke (cr);
      }

    const double mid = p.grey_point_target;
    const double white
        = std::log2 (std::max (mid, double (p.white_point_target)) / mid);
    // the display strip spans twelve stops at 100%. the first nonzero
    // sRGB code marks its effective black (filmicrgb.c:3945)
    const double start = std::log2 (100 / mid) - 12;
    const double black
        = std::log2 (std::max (double (p.black_point_target),
                               100 * std::exp2 (-11.685887601778058))
                     / mid);
    const double right
        = std::ceil (std::max (white, double (p.white_point_source)));
    const double unit
        = (ctx.width - left - margin)
          / (right
             + std::ceil (std::max (-start, -double (p.black_point_source))));
    const auto x
        = [&] (double ev) { return ctx.width - margin + (ev - right) * unit; };
    const auto output = [&] (int i)
      {
        const double ev
            = std::log2 (std::max (1e-50, 100 * values (i, 2) / mid));
        return x (ev < 0 ? std::max (ev, black) : std::min (ev, white));
      };
    const auto input = [&] (int i)
      {
        return x (p.black_point_source
                  + values (i, 0)
                        * (p.white_point_source - p.black_point_source));
      };
    cairo_move_to (cr, input (257), from);
    cairo_line_to (cr, input (259), from);
    cairo_line_to (cr, output (259), to);
    cairo_line_to (cr, output (257), to);
    cairo_set_source_rgb (cr, .37, .37, .37);
    cairo_fill (cr);

    const auto zone = [&] (double ev, double y, double light)
      {
        const double shade = std::pow (light, 1 / 2.4);
        cairo_set_source_rgb (cr, shade, shade, shade);
        cairo_rectangle (cr, x (ev), y - half, unit, 2 * half);
        cairo_fill_preserve (cr);
        cairo_set_source_rgb (cr, .75, .5, 0.);
        cairo_set_line_width (cr, 1);
        cairo_stroke (cr);
      };
    for (int i = 0; i < white - start; ++i)
      zone (start + i, up, std::exp2 (i - 11));
    for (int i = int (std::floor (p.black_point_source));
         i < p.white_point_source; ++i)
      {
        zone (i, down, .1845 * std::exp2 (i));
        if (i > p.black_point_source)
          {
            cairo_set_line_width (cr, i == 0 ? 2 : 1);
            cairo_move_to (cr, x (i), from);
            cairo_line_to (cr, output (277 + i), to);
            cairo_stroke (cr);
          }
      }
    cairo_set_line_width (cr, 2);
    for (const auto &[scene, display] :
         { std::pair{ p.black_point_source, black },
           std::pair{ p.white_point_source, white } })
      {
        cairo_move_to (cr, x (scene), from);
        cairo_line_to (cr, x (display), to);
      }
    for (double ev : { black, 0., white })
      {
        cairo_move_to (cr, x (ev), to);
        cairo_line_to (cr, x (ev), up - half - 8);
      }
    for (float ev : { p.black_point_source, 0.f, p.white_point_source })
      {
        cairo_move_to (cr, x (ev), from);
        cairo_line_to (cr, x (ev), down + half + 8);
      }
    cairo_stroke (cr);
    text (cr, x (black), up - 21,
          std::format ("{:.0f}", p.black_point_target));
    text (cr, x (0), up - 21, std::format ("{:.0f}", mid));
    text (cr, x (white), up - 21,
          std::format ("{:.0f}", p.white_point_target));
    for (float ev : { p.black_point_source, 0.f, p.white_point_source })
      text (cr, x (ev), down + 31, std::format ("{:+.1f}", ev));
  }

  void
  draw (const paint_context &ctx) const
  {
    const auto curve = prepare_filmic (p);
    const float range = p.white_point_source - p.black_point_source;
    const float l = std::max (curve.toe, 1e-6f) / 3,
                r = std::max (1 - curve.shoulder, 1e-6f) / 3;
    samples values (294, 4);
    if (dt_hl_filmicrgb_graph_cpu (
            p.gray (), p.black_point_source, range, p.output_power, curve.toe,
            curve.shoulder, p.shadows == filmic_curve::safe,
            p.highlights == filmic_curve::safe, curve.slope, curve.intercept,
            curve.a[0], curve.a[1], curve.b[0], curve.b[1],
            1 + p.saturation / 50, l * l, r * r,
            p.version == filmic_science::v3, 0, mode != 0, values))
      return;
    auto *cr = ctx.cr;
    cairo_set_font_size (cr, 14);
    const std::array titles{ _ ("look only"), _ ("look + mapping (lin)"),
                             _ ("look + mapping (log)"),
                             _ ("dynamic range mapping") };
    text (cr, ctx.width - 4, 16, titles[mode], 1);
    if (hover)
      {
        cairo_set_line_width (cr, 1);
        for (int y : { 26, 50 })
          cairo_rectangle (cr, ctx.width - 21, y, 19, 19);
        cairo_stroke (cr);
        cairo_arc (cr, ctx.width - 11.5, 35.5, 5.5, -1.2, 4.1);
        cairo_stroke (cr);
        cairo_move_to (cr, ctx.width - 13, 32);
        cairo_rel_line_to (cr, 3, -3);
        cairo_rel_line_to (cr, -3, -2);
        cairo_stroke (cr);
        text (cr, ctx.width - 12, 65, "A");
        cairo_rectangle (cr, ctx.width / 2. - 32, ctx.height - 4, 64, 2);
        cairo_fill (cr);
      }
    if (mode == 3)
      return ranges (ctx, values);
    const double left = labels ? 34 : 5, top = 26, w = ctx.width - left - 28,
                 h = ctx.height - top - (labels ? 40 : 10);
    const auto axis = [&] (double v)
      { return mode == 2 ? std::log1p (19 * v) / std::log (20.) : v; };
    const auto x = [&] (int i)
      {
        const float t = values (i, 0);
        if (mode && i < 256)
          return left + w * axis (std::pow (i / 255., 2.4));
        return left
               + w
                     * axis (mode == 0 ? t
                                       : p.gray ()
                                             * std::exp2 (p.black_point_source
                                                          + t * range));
      };
    const auto y = [&] (int i)
      {
        return top
               + h
                     * (1
                        - axis (std::clamp (values (i, mode == 0 ? 1 : 2), 0.f,
                                            1.f)));
      };
    if (labels)
      {
        text (cr, left, 16, _ ("% display"), 0);
        text (cr, left + w / 2, ctx.height - 7, _ ("EV scene"));
        for (int i : { 256, 258, 260 })
          {
            text (cr, left - 6, y (i) + 4,
                  std::format ("{:.0f}", 100 * values (i, 2)), 1);
            if (x (i) <= left + w + 1)
              text (cr, x (i), top + h + 18,
                    std::format ("{:+.1f}", p.black_point_source
                                                + values (i, 0) * range));
          }
      }
    cairo_rectangle (cr, left, top, w, h);
    cairo_set_source_rgb (cr, .37, .37, .37);
    cairo_fill (cr);
    cairo_set_source_rgb (cr, .16, .16, .16);
    cairo_set_line_width (cr, .7);
    for (int i = 0; i <= 4; ++i)
      {
        const auto t = axis (i / 4.);
        cairo_move_to (cr, left + w * t, top);
        cairo_rel_line_to (cr, 0, h);
        cairo_move_to (cr, left, top + h * (1 - t));
        cairo_rel_line_to (cr, w, 0);
      }
    cairo_move_to (cr, left, top + h);
    cairo_line_to (cr, left + w, top);
    cairo_stroke (cr);
    cairo_rectangle (cr, left - 4, top - 4, w + 8, h + 8);
    cairo_clip (cr);
    if (p.version < filmic_science::v6)
      {
        cairo_set_source_rgb (cr, .6, .6, .6);
        for (int i = 0; i < 256; ++i)
          cairo_line_to (cr, x (i), top + h * (1 - values (i, 3)));
        cairo_stroke (cr);
      }
    cairo_set_line_width (cr, 2);
    cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to (cr, left, top + h);
    for (int i = 0; i < 256; ++i)
      {
        const bool outside = values (i, 1) < values (256, 1) - 1e-5f
                             || values (i, 1) > values (260, 1) + 1e-5f;
        cairo_set_source_rgb (cr, 1, outside ? .55 : 1, outside ? 0 : 1);
        cairo_line_to (cr, x (i), y (i));
        cairo_stroke (cr);
        cairo_move_to (cr, x (i), y (i));
      }
    for (int i : { 256, 260, 257, 259, 258 })
      {
        cairo_arc (cr, x (i), y (i), 4, 0, 2 * G_PI);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_fill_preserve (cr);
        if (i == 258)
          {
            cairo_set_source_rgb (cr, 1, curve.clamped ? 0 : .6, 0);
            cairo_stroke (cr);
          }
        else
          cairo_new_path (cr);
      }
  }
};

struct controls
{
  panel_context context;
  instance_id id;
  graph chart{};
  std::optional<gesture> drag{};
  filmicrgb_settings start{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  std::shared_ptr<canvas_claim> claim{};
  GtkWidget *mask = nullptr;
  gtk::connections links{};
  std::map<std::string_view, GtkWidget *> fields{};
  bool refreshing = false;

  void
  update (const filmicrgb_settings &p)
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ id, operation_values (p), drag });
  }

  void
  slider (const char *key, drag_phase phase, double value)
  {
    if (phase == drag_phase::begin)
      {
        const auto now = context.find<filmicrgb_settings> (id);
        if (!now)
          return;
        start = *now;
        drag = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update && drag && context.find (id))
      {
        auto values = operation_values (start);
        values.fields.at (key) = float (value);
        auto p = values.as<filmicrgb_settings> ();
        p.changed (key, start);
        update (p);
      }
    else if (auto token = std::exchange (drag, {}))
      context.actions.send (context.editor.id (),
                            end_drag{ *token, phase == drag_phase::cancel });
  }

  GtkWidget *
  toggle (const char *key, bool filmicrgb_settings::*member)
  {
    const auto &spec = slider_spec (filmicrgb_settings::name, key);
    auto *button = gtk_check_button_new ();
    auto *label = gtk_label_new (_ (spec.label));
    gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign (GTK_LABEL (label), 0);
    gtk_check_button_set_child (GTK_CHECK_BUTTON (button), label);
    gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ (spec.label), -1);
    if (spec.tooltip)
      gtk_widget_set_tooltip_text (button, _ (spec.tooltip));
    gtk::attach<field_address> (button, id, key);
    links.push_back (
        gtk::connect (button, "toggled",
                      [this, key, member] (GtkCheckButton *w)
                        {
                          if (refreshing)
                            return;
                          if (auto p = context.find<filmicrgb_settings> (id))
                            {
                              const auto before = *p;
                              (*p).*member = gtk_check_button_get_active (w);
                              p->changed (key, before);
                              update (*p);
                            }
                        }));
    return fields[key] = button;
  }

  void
  picker (GtkWidget *button, filmic_pick pick)
  {
    gtk_widget_set_sensitive (button, bool (context.pick_area));
    links.push_back (gtk::connect (
        button, "clicked",
        [this, pick, button]
          {
            if (!context.find (id))
              return;
            context.arm (
                { button, id, measurement_space::working, true }, pending,
                [this, pick] (const picked_colors &reading)
                  {
                    const auto &v = reading.input;
                    auto p = context.find<filmicrgb_settings> (id);
                    if (!p)
                      return;
                    const auto &m
                        = working_profile (context.editor.current ()->working)
                              .to_xyz;
                    Halide::Runtime::Buffer<float, 1> gray (1);
                    if (dt_hl_filmicrgb_pick_cpu (
                            v.mean[0], v.mean[1], v.mean[2],
                            int (p->preserve_color), m[1], m[4], m[7], gray))
                      return;
                    p->tune (pick, gray (0), std::ranges::max (v.minimum),
                             std::ranges::max (v.maximum));
                    update (*p);
                  });
          }));
  }

  void
  refresh (const filmicrgb_settings &p)
  {
    pending.reset ();
    if (!chart.area)
      return;
    refreshing = true;
    chart.p = p;
    gtk_widget_queue_draw (chart.area);
    gtk_widget_set_visible (fields.at ("grey_point_source"), p.custom_grey);
    gtk_widget_set_visible (fields.at ("grey_point_target"), p.custom_grey);
    gtk_widget_set_visible (fields.at ("output_power"), !p.auto_hardness);
    gtk_widget_set_visible (fields.at ("preserve_color"),
                            p.version != filmic_science::v7);
    for (auto key :
         { "reconstruct_grey_vs_color", "reconstruct_bloom_vs_details" })
      gtk_widget_set_sensitive (fields.at (key),
                                p.enable_highlight_reconstruction);
    gtk_widget_set_sensitive (fields.at ("reconstruct_structure_vs_texture"),
                              p.enable_highlight_reconstruction
                                  && p.reconstruct_bloom_vs_details != -100);
    gtk_check_button_set_active (GTK_CHECK_BUTTON (fields.at ("custom_grey")),
                                 p.custom_grey);
    gtk_check_button_set_active (
        GTK_CHECK_BUTTON (fields.at ("auto_hardness")), p.auto_hardness);
    gtk_check_button_set_active (
        GTK_CHECK_BUTTON (fields.at ("enable_highlight_reconstruction")),
        p.enable_highlight_reconstruction);
    auto *sat = fields.at ("saturation");
    const bool mid
        = p.version == filmic_science::v4 || p.version == filmic_science::v5;
    const auto &spec = slider_spec (filmicrgb_settings::name, "saturation");
    bauhaus::set_label (sat, p.version == filmic_science::v7 ? _ (spec.label)
                             : mid ? _ ("mid-tones saturation")
                                   : _ ("extreme luminance saturation"));
    gtk_widget_set_tooltip_text (
        sat, p.version == filmic_science::v7 ? _ (spec.tooltip)
             : mid ? _ ("desaturates the output of the module specifically at "
                        "medium luminances")
                   : _ ("desaturates the output of the module specifically at "
                        "extreme luminances"));
    refreshing = false;
  }

  void
  show_mask ()
  {
    if (!gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (mask)))
      {
        claim.reset ();
        return;
      }
    if (!context.find (id))
      return;
    claim = context.take_canvas (
        { .view =
              [target = id] (render_options &options)
            {
              options.view
                  = view_of<filmicrgb_settings> (target, filmicrgb_view{});
            },
          .ended =
              [this]
            {
              gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (mask), false);
            } });
  }
};

panel_content
_build (const panel_context &c, instance_id id, bool quick)
{
  auto panel = field_panel (c, id, quick);
  auto state = std::make_shared<controls> (controls{ c, id });
  auto &s = *state;
  for (const auto &spec : operation (filmicrgb_settings::name).fields)
    if (auto *w = field_control (panel, spec.key))
      s.fields[spec.key] = w;
  for (auto key :
       { "white_point_source", "black_point_source", "grey_point_source",
         "security_factor", "reconstruct_threshold", "reconstruct_feather" })
    if (auto *w = field_control (panel, key))
      bauhaus::set_change (w, [state, key] (drag_phase phase, double v)
                             { state->slider (key, phase, v); });
  for (const auto &[key, pick] :
       { std::pair{ "white_point_source", filmic_pick::white },
         { "black_point_source", filmic_pick::black },
         { "grey_point_source", filmic_pick::gray } })
    if (auto *w = field_control (panel, key))
      s.picker (bauhaus::add_picker (
                    w, _ (slider_spec (filmicrgb_settings::name, key).label)),
                pick);

  std::vector<tab_fields> pages;
  GtkNotebook *book = nullptr;
  if (!quick)
    {
      auto *box = GTK_BOX (panel.widget);
      auto &chart = s.chart;
      if (auto *preferences = c.preferences)
        {
          chart.preferences = preferences;
          chart.height = preferences->get (graph_height);
          chart.mode = preferences->get (graph_mode);
          chart.labels = preferences->get (graph_labels);
        }
      chart.area = drawing_area (_ ("graph"), 120, chart.height,
                                 [state] (const paint_context &ctx)
                                   { state->chart.draw (ctx); });
      chart.bind ();
      gtk_box_prepend (box, chart.area);
      book = GTK_NOTEBOOK (gtk_notebook_new ());
      gtk_notebook_set_show_border (book, false);
      gtk_widget_add_css_class (GTK_WIDGET (book), "operation-tabs");
      gtk_box_append (box, GTK_WIDGET (book));
      const auto page = [&] (const char *name)
        {
          pages.emplace_back ();
          auto *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 3);
          auto *tab = gtk_label_new (name);
          gtk_label_set_ellipsize (GTK_LABEL (tab), PANGO_ELLIPSIZE_END);
          gtk_widget_set_tooltip_text (tab, name);
          gtk_notebook_append_page (book, content, tab);
          g_object_set (gtk_notebook_get_page (book, content), "tab-expand",
                        true, "tab-fill", true, nullptr);
          return GTK_BOX (content);
        };
      const auto move
          = [&] (GtkBox *destination, std::initializer_list<const char *> keys)
        {
          for (const auto key : keys)
            {
              auto *widget = s.fields.at (key);
              pages.back ().add (widget);
              auto held = gtk::hold (widget);
              gtk_box_remove (box, widget);
              gtk_box_append (destination, widget);
            }
        };
      auto *scene = page (_ ("scene"));
      move (scene, { "grey_point_source", "white_point_source",
                     "black_point_source", "security_factor" });
      const auto row
          = [] (GtkBox *parent, const char *title, GtkWidget *widget)
        {
          auto *line = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
          auto *label = gtk_label_new (title);
          gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
          gtk_label_set_xalign (GTK_LABEL (label), 0);
          gtk_widget_set_hexpand (label, true);
          gtk_box_append (GTK_BOX (line), label);
          gtk_box_append (GTK_BOX (line), widget);
          gtk_box_append (parent, line);
        };
      auto *pick = bauhaus::picker_button (_ ("auto tune levels"));
      row (scene, _ ("auto tune levels"), pick);
      s.picker (pick, filmic_pick::levels);
      auto *reconstruct = page (_ ("reconstruct"));
      gtk_box_append (reconstruct, gtk_label_new (_ ("highlights clipping")));
      gtk_box_append (
          reconstruct,
          s.toggle ("enable_highlight_reconstruction",
                    &filmicrgb_settings::enable_highlight_reconstruction));
      pages.back ().add (s.fields.at ("enable_highlight_reconstruction"));
      move (reconstruct, { "reconstruct_threshold", "reconstruct_feather" });
      s.mask = toggle_button (_ ("display highlight reconstruction mask"),
                              [] (const paint_context &ctx)
                                {
                                  cairo_arc (ctx.cr, ctx.width / 2.,
                                             ctx.height / 2., 6, 0, 2 * G_PI);
                                  cairo_fill (ctx.cr);
                                });
      row (reconstruct, _ ("display highlight reconstruction mask"), s.mask);
      gtk_widget_set_sensitive (s.mask, bool (c.take_canvas));
      s.links.push_back (gtk::connect (s.mask, "toggled", [self = state.get ()]
                                         { self->show_mask (); }));
      gtk_box_append (reconstruct, gtk_label_new (_ ("balance")));
      move (reconstruct,
            { "reconstruct_structure_vs_texture",
              "reconstruct_bloom_vs_details", "reconstruct_grey_vs_color" });
      move (page (_ ("look")), { "contrast", "output_power", "latitude",
                                 "balance", "saturation" });
      move (page (_ ("display")), { "black_point_target", "grey_point_target",
                                    "white_point_target" });
      auto *options = page (_ ("options"));
      move (options, { "version", "preserve_color", "highlights", "shadows" });
      gtk_box_append (
          options, s.toggle ("custom_grey", &filmicrgb_settings::custom_grey));
      gtk_box_append (options, s.toggle ("auto_hardness",
                                         &filmicrgb_settings::auto_hardness));
      pages.back ().add (s.fields.at ("custom_grey"));
      pages.back ().add (s.fields.at ("auto_hardness"));
      move (options, { "high_quality_reconstruction", "noise_level",
                       "noise_distribution" });
    }
  s.refresh (present (c.find<filmicrgb_settings> (id)));
  panel.refresh
      = [state, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      state->refresh (item.params.as<filmicrgb_settings> ());
    };
  panel.unbind = [state, unbind = std::move (panel.unbind)]
    {
      state->pending.reset ();
      state->links.clear ();
      state->claim.reset ();
      if (state->chart.area)
        unbind_input (state->chart.area);
      unbind ();
      if (auto token = std::exchange (state->drag, {}))
        state->context.actions.send (token->session, end_drag{ *token, true });
    };
  if (book)
    {
      bind_tabs (
          panel, c, id, book, { .elements = filmicrgb_actions () },
          std::move (pages),
          [] (settings &next, const settings &before, std::string_view key)
            {
              auto p = next.as<filmicrgb_settings> ();
              p.changed (key, before.as<filmicrgb_settings> ());
              next = p;
            });
    }
  return panel;
}
}

panel_content
filmicrgb_panel (const panel_context &c, instance_id id)
{
  return _build (c, id, false);
}
panel_content
filmicrgb_quick (const panel_context &c, instance_id id)
{
  return _build (c, id, true);
}
}
