/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "ops/agx/curve.h"
#include "runtime/analysis.h"
#include "runtime/point.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
agx_actions ()
{
  static constexpr std::array tabs{
    tab_element ("page/settings", N_ ("settings")),
    tab_element ("page/curve", N_ ("curve")),
    tab_element ("page/primaries", N_ ("primaries"))
  };
  return tabs;
}

namespace
{
constexpr auto group = "plugins/darkroom/agx";
const setting<bool> curve_tab{ group, "enable_curve_tab",
                               N_ ("enable the curve tab") };
const setting<bool> warnings{ group, "enable_curve_warnings",
                              N_ ("show curve warnings"), true };
const setting<bool> show_look{ group, "look_always_visible",
                               N_ ("always show look controls") };
const setting<bool> graph_open{ group, "expand_curve_graph",
                                N_ ("show curve") };
const setting<bool> advanced_open{ group, "expand_curve_advanced",
                                   N_ ("advanced curve parameters") };
const setting<bool> look_open{ group, "expand_look_params", N_ ("look") };
const setting<int> graph_height{
  group, "curve_graph_height", N_ ("curve graph height"), 200, 100, 300
};

GtkWidget *
_box (GtkWidget *parent = nullptr,
      GtkOrientation direction = GTK_ORIENTATION_VERTICAL)
{
  auto *w = gtk_box_new (direction, 4);
  if (parent)
    gtk_box_append (GTK_BOX (parent), w);
  return w;
}

void
_section (GtkWidget *box, const char *title)
{
  gtk_box_append (GTK_BOX (box), gtk_label_new (title));
  gtk_box_append (GTK_BOX (box),
                  gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
}

void
_paint (const paint_context &ctx, const agx_settings &p,
        const agx_curve &curve)
{
  auto *cr = ctx.cr;
  const double w = std::max (1, ctx.width - 48),
               h = std::max (1, ctx.height - 40);
  cairo_translate (cr, 41, 10);
  cairo_set_source_rgb (cr, .22, .22, .22);
  cairo_rectangle (cr, 0, 0, w, h);
  cairo_fill (cr);
  cairo_set_font_size (cr, 11);
  const auto label
      = [cr] (const std::string &text, double x, double y, double align)
    {
      cairo_text_extents_t size;
      cairo_text_extents (cr, text.c_str (), &size);
      cairo_move_to (cr, x - size.width * align, y + size.height / 2);
      cairo_show_text (cr, text.c_str ());
    };
  cairo_set_source_rgba (cr, .95, .95, .95, .8);
  cairo_set_line_width (cr, .5);
  cairo_move_to (cr, 0, h);
  cairo_line_to (cr, w, 0);
  cairo_stroke (cr);
  const std::array dashes{ 4. / ctx.scale, 4. / ctx.scale };
  cairo_set_dash (cr, dashes.data (), 2, 0);
  for (int stop = -4; stop <= 3; ++stop)
    {
      const double linear = std::min (1., .18 * std::exp2 (stop));
      const double y = h * (1 - std::pow (linear, 1 / curve.gamma));
      cairo_move_to (cr, 0, y);
      cairo_line_to (cr, w, y);
      label (std::format ("{:.0f}%", 100 * linear * curve.headroom), -4, y, 1);
    }
  for (int ev = int (std::ceil (p.black_ev)); ev <= p.white_ev; ++ev)
    {
      const double x = w * (ev - p.black_ev) / p.range ();
      cairo_move_to (cr, x, 0);
      cairo_line_to (cr, x, h);
      if (ev % 5 == 0 || ev == std::ceil (p.black_ev)
          || ev == std::floor (p.white_ev))
        label (std::to_string (ev), x, h + 9, .5);
    }
  cairo_stroke (cr);
  cairo_set_dash (cr, nullptr, 0, 0);
  cairo_set_line_width (cr, 2);
  auto point = [&] (float x) { return h * (1 - curve.graph (x)); };
  for (int i = 0; i < 200; ++i)
    {
      const float x = i / 200.f, next = (i + 1) / 200.f;
      if ((curve.toe.fallback && x < curve.toe.x)
          || (curve.shoulder.fallback && next > curve.shoulder.x))
        cairo_set_source_rgb (cr, .75, .5, 0);
      else
        gdk_cairo_set_source_rgba (cr, &ctx.color);
      cairo_move_to (cr, x * w, point (x));
      cairo_line_to (cr, next * w, point (next));
      cairo_stroke (cr);
    }
  gdk_cairo_set_source_rgba (cr, &ctx.color);
  for (float x : { curve.toe.x, p.pivot_x, curve.shoulder.x })
    {
      cairo_arc (cr, w * x, point (x), 4, 0, 2 * G_PI);
      cairo_fill (cr);
    }
  cairo_rectangle (cr, w * .4, h + 24, w * .2, 2);
  cairo_fill (cr);
}

enum class sample
{
  black,
  white,
  both,
  pivot,
  output
};

void
_set_slider (agx_settings &p, const field_spec &field, double value)
{
  const std::string_view key = field.key;
  const float v = value / field.display_scale;
  if (key == "range_white_relative_ev")
    p.set_range (p.black_ev, v);
  else if (key == "range_black_relative_ev")
    p.set_range (v, p.white_ev);
  else if (key == "dynamic_range_scaling")
    {
      const float ratio = (1 + v) / (1 + p.scaling);
      p.set_range (p.black_ev * ratio, p.white_ev * ratio);
      p.scaling = v;
    }
  else if (key == "curve_pivot_x")
    p.pivot_x = std::clamp ((v - p.black_ev) / p.range (), 0.f, 1.f);
  else
    {
      operation_values params = p;
      params.fields.at (field.key) = v;
      p = params.as<agx_settings> ();
    }
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context c;
  instance_id id;
  gtk::connections links{};
  gtk::connection pivot_picker{};
  std::optional<gesture> active{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  std::optional<job<float>> measurement{};
  gtk::wakeup ready{ [this]
                       {
                         if (auto done = take_finished (measurement))
                           if (*std::exchange (pending, {})
                               == c.editor.current ())
                             read (done->get ());
                       } };
  bool bound = true, updating = false;
  GtkWidget *basic = nullptr, *pivot = nullptr, *graph = nullptr,
            *gamma = nullptr, *pre = nullptr, *post = nullptr, *copy = nullptr,
            *toe_warning = nullptr, *shoulder_warning = nullptr;
  std::map<const field_spec *, GtkWidget *> sliders;
  std::map<const field_spec *, GtkWidget *> switches;
  GtkWidget *base = nullptr;
  float low = 0, high = 0;
  int start_height = 0;

  controls (const panel_context &c, instance_id id) : c (c), id (id) {}

  bool
  preference (const setting<bool> &s) const
  {
    return c.preferences ? c.preferences->get (s) : s.initial;
  }
  float
  headroom () const
  {
    return c.editor.current ()->output.peak / DT_HDR_REFERENCE_WHITE_NITS;
  }

  GtkWidget *
  section (GtkWidget *parent, const setting<bool> &s)
  {
    auto *fold = gtk_expander_new (_ (s.label));
    gtk_expander_set_expanded (GTK_EXPANDER (fold), preference (s));
    auto *box = _box ();
    gtk_expander_set_child (GTK_EXPANDER (fold), box);
    gtk_box_append (GTK_BOX (parent), fold);
    if (c.preferences)
      links.push_back (gtk::connect (
          fold, "notify::expanded",
          [this, &s, fold]
            {
              c.preferences->set (
                  s, bool (gtk_expander_get_expanded (GTK_EXPANDER (fold))));
            }));
    return box;
  }

  void
  change (const std::function<void (agx_settings &)> &update)
  {
    if (!bound || updating)
      return;
    if (auto p = c.find<agx_settings> (id))
      {
        update (*p);
        if (p->auto_gamma)
          p->gamma = agx_curve (*p).gamma;
        c.actions.send (c.editor.id (), replace_settings{ id, *p, active });
      }
  }

  void
  finish (bool cancel)
  {
    if (auto token = std::exchange (active, {}))
      c.actions.send (token->session, end_drag{ *token, cancel });
  }

  void
  drag (const field_spec &field, drag_phase phase, double value)
  {
    if (!bound || !c.find (id))
      return;
    if (phase == drag_phase::begin)
      active = c.actions.begin (c.editor.id (), id);
    else if (phase == drag_phase::update)
      {
        if (!active)
          return;
        change ([&] (agx_settings &p) { _set_slider (p, field, value); });
      }
    else
      finish (phase == drag_phase::cancel);
  }

  void
  clear_reading ()
  {
    pending.reset ();
    if (measurement)
      measurement->cancel ();
    measurement.reset ();
  }

  void
  pick (GtkWidget *button, sample which)
  {
    if (!c.find (id))
      return;
    clear_reading ();
    c.arm (
        { button, id, measurement_space::working, true }, pending,
        [this, which] (const picked_colors &reading)
          {
            const auto &v = reading.input;
            change (
                [&] (agx_settings &p)
                  {
                    const auto ev = [] (float x)
                      { return std::log2 (std::max (x, 1e-6f) / .18f); };
                    if (which == sample::pivot || which == sample::output)
                      {
                        const auto &m
                            = working_profile (c.editor.current ()->working)
                                  .to_xyz;
                        const float y = m[1] * v.mean[0] + m[4] * v.mean[1]
                                        + m[7] * v.mean[2];
                        const float x = std::clamp (
                            (ev (y) - p.black_ev) / p.range (), 0.f, 1.f);
                        // picking an output always samples the SDR curve, also
                        // on an HDR display
                        if (which == sample::output)
                          p.pivot_y
                              = std::pow (agx_curve (p).graph (x), p.gamma);
                        p.pivot_x = x;
                      }
                    else
                      p.set_range (which == sample::white
                                       ? p.black_ev
                                       : ev (std::ranges::min (v.minimum))
                                             * (1 + p.scaling),
                                   which == sample::black
                                       ? p.white_ev
                                       : ev (std::ranges::max (v.maximum))
                                             * (1 + p.scaling));
                  });
          });
  }

  gtk::connection
  picker (GtkWidget *widget, sample which, const char *name)
  {
    auto *button = bauhaus::add_picker (widget, name);
    gtk_widget_set_sensitive (button, bool (c.pick_area));
    return gtk::connect (button, "clicked",
                         [this, which, button] { pick (button, which); });
  }

  void
  read (float ev)
  {
    change (
        [ev] (agx_settings &p)
          {
            p.set_range ((-8 + .5f * ev) * (1 + p.scaling),
                         (4 + .8f * ev) * (1 + p.scaling));
          });
  }

  void
  read_exposure ()
  {
    if (!c.find (id))
      return;
    clear_reading ();
    const auto image = c.editor.current ();
    std::optional<exposure_settings> exposure;
    for (const auto &item : image->stack)
      if (item.enabled && item.params.is<exposure_settings> ())
        {
          if (!exposure || !item.coverage)
            exposure = item.params.as<exposure_settings> ();
          if (!item.coverage)
            break;
        }
    if (!exposure)
      read (0);
    else if (!exposure->deflicker)
      read (exposure->ev + exposure_compensation (*exposure, c.facts));
    else if (c.original && c.workers)
      {
        pending = std::make_shared<const edit_session::snapshot> (image);
        measurement = c.workers->submit (
            [source = c.original, p = *exposure] (std::stop_token)
              {
                return deflicker_ev (analyze_raw (*source), p.percentile,
                                     p.target);
              },
            ready.remote ());
      }
  }

  GtkWidget *
  slider (GtkWidget *box, const char *key, std::optional<double> reset = {})
  {
    const auto &f = slider_spec ("agx", key);
    auto limits = field_limits (f);
    if (reset)
      limits.reset = *reset;
    if (std::string_view (key) == "curve_pivot_x")
      limits = { low, high, 0, 0, 2, low, high, " EV" };
    auto *w = bauhaus::slider (_ (f.label), limits, limits.reset,
                               [this, &f] (drag_phase phase, double value)
                                 { drag (f, phase, value); });
    gtk::attach<field_address> (w, id, f.key);
    gtk_widget_set_tooltip_text (w, _ (f.tooltip));
    gtk_box_append (GTK_BOX (box), w);
    sliders[&f] = w;
    return w;
  }

  GtkWidget *
  toggle (GtkWidget *box, const char *key)
  {
    const auto &f = slider_spec ("agx", key);
    auto *w = gtk_check_button_new_with_label (_ (f.label));
    gtk::attach<field_address> (w, id, f.key);
    gtk_widget_set_tooltip_text (w, _ (f.tooltip));
    gtk_box_append (GTK_BOX (box), w);
    switches[&f] = w;
    links.push_back (gtk::connect (
        w, "toggled",
        [this, key, w]
          {
            change (
                [&] (agx_settings &p)
                  {
                    operation_values values = p;
                    values.fields.at (key) = bool (
                        gtk_check_button_get_active (GTK_CHECK_BUTTON (w)));
                    p = values.as<agx_settings> ();
                  });
          }));
    return w;
  }

  GtkWidget *
  warning (GtkWidget *slider, const char *tip)
  {
    auto *w = gtk_image_new_from_icon_name ("dialog-warning-symbolic");
    gtk_widget_set_tooltip_text (w, tip);
    gtk_box_append (GTK_BOX (slider), w);
    return w;
  }

  void
  refresh (const instance &item)
  {
    if (!bound)
      return;
    clear_reading ();
    updating = true;
    const auto p = item.params.as<agx_settings> ();
    if (low != p.black_ev || high != p.white_ev)
      {
        if (pivot)
          {
            bauhaus::set_change (pivot, {});
            gtk_box_remove (GTK_BOX (basic), pivot);
          }
        low = p.black_ev;
        high = p.white_ev;
        pivot = slider (basic, "curve_pivot_x");
        pivot_picker = picker (pivot, sample::pivot,
                               _ ("pick the pivot relative to mid-gray"));
        gtk_box_reorder_child_after (
            GTK_BOX (basic), pivot,
            gtk_widget_get_next_sibling (gtk_widget_get_first_child (basic)));
      }
    for (auto [field, w] : sliders)
      bauhaus::set_value (
          w, w == pivot
                 ? std::clamp (p.pivot_ev (), low, high)
                 : display_value (*field, item.params.get (field->key)));
    for (auto [field, w] : switches)
      gtk_check_button_set_active (
          GTK_CHECK_BUTTON (w),
          field_of<bool> (item.params.fields, field->key));
    bauhaus::set_choice (base, int (p.primaries.base));
    gtk_widget_set_visible (gamma, !p.auto_gamma);
    gtk_widget_set_visible (pre, !p.primaries.disabled);
    gtk_widget_set_visible (post, !p.primaries.reverse);
    gtk_widget_set_sensitive (copy,
                              !p.primaries.reverse && !p.primaries.disabled);
    const agx_curve curve (p, headroom ());
    gtk_widget_set_visible (toe_warning,
                            preference (warnings) && curve.toe.fallback);
    gtk_widget_set_visible (shoulder_warning,
                            preference (warnings) && curve.shoulder.fallback);
    gtk_widget_queue_draw (graph);
    updating = false;
  }

  void
  resize (int height, bool persist)
  {
    height = std::clamp (height, graph_height.minimum, graph_height.maximum);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (graph), height);
    if (persist && c.preferences)
      c.preferences->set (graph_height, height);
  }

  void
  curve_controls (GtkWidget *page)
  {
    graph = drawing_area (_ ("tone mapping curve"), 0,
                          c.preferences ? c.preferences->get (graph_height)
                                        : graph_height.initial,
                          [this] (const paint_context &ctx)
                            {
                              if (auto p = c.find<agx_settings> (id))
                                _paint (ctx, *p, agx_curve (*p, headroom ()));
                            });
    gtk_widget_set_focusable (graph, true);
    gtk_widget_set_tooltip_text (graph, _ ("tone mapping curve"));
    gtk_box_append (GTK_BOX (section (page, graph_open)), graph);
    bind_input (graph,
                { .drag =
                      [this] (drag_phase phase, pointer_sample point)
                    {
                      if (phase == drag_phase::begin)
                        {
                          const int height = gtk_widget_get_height (graph);
                          if (point.y >= height - 5)
                            start_height = height;
                        }
                      else if (start_height)
                        {
                          resize (phase == drag_phase::cancel
                                      ? start_height
                                      : int (std::lround (point.y)) + 2,
                                  phase == drag_phase::end);
                          if (phase != drag_phase::update)
                            start_height = 0;
                        }
                    },
                  .motion =
                      [this] (pointer_sample point)
                    {
                      gtk_widget_set_cursor_from_name (
                          graph, point.y >= gtk_widget_get_height (graph) - 5
                                     ? "ns-resize"
                                     : nullptr);
                    },
                  .scroll =
                      [this] (pointer_sample point, double, double dy)
                    {
                      if (!(point.modifiers & GDK_SHIFT_MASK)
                          || !(point.modifiers & GDK_ALT_MASK))
                        return false;
                      resize (gtk_widget_get_height (graph)
                                  - int (std::lround (10 * dy)),
                              true);
                      return true;
                    },
                  .discrete = true });
    auto *advanced = section (page, advanced_open);
    for (auto key : { "curve_linear_ratio_above_pivot",
                      "curve_target_display_white_ratio", "hdr_purity",
                      "curve_linear_ratio_below_pivot",
                      "curve_target_display_black_ratio" })
      slider (advanced, key);
    toggle (advanced, "auto_gamma");
    gamma = slider (advanced, "curve_gamma");
  }

  void
  colors (GtkWidget *box, bool reverse)
  {
    for (int i = 0; i < 3; ++i)
      for (bool angle : { false, true })
        {
          constexpr std::array names{ "red", "green", "blue" };
          const auto key
              = std::format ("{}_{}", names[i],
                             angle ? (reverse ? "unrotation" : "rotation")
                                   : (reverse ? "outset" : "inset"));
          auto *w = slider (box, key.c_str (), 0);
          std::vector<bauhaus::stop> stops;
          for (int j = 0; j <= 12; ++j)
            {
              const float t = j / 12.f;
              const float hue
                  = i / 3.f
                    + (angle ? (t - .5f) * (reverse ? -1 : 1) / 3.f : 0);
              GdkRGBA color{ 0, 0, 0, 1 };
              gtk_hsv_to_rgb (hue - std::floor (hue),
                              angle ? .7f : (reverse ? t : 1 - t), 1,
                              &color.red, &color.green, &color.blue);
              stops.push_back ({ t, color });
            }
          bauhaus::set_gradient (w, std::move (stops));
        }
  }

  void
  primary_controls (GtkWidget *page)
  {
    const auto &f = slider_spec ("agx", "base_primaries");
    std::vector<bauhaus::option> options;
    for (auto name : f.choices)
      options.push_back ({ int (options.size ()), _ (name) });
    base = bauhaus::chooser (
        _ (f.label), options, int (agx_base::rec2020),
        [weak = weak_from_this ()] (int value)
          {
            if (auto self = weak.lock ())
              self->change ([value] (agx_settings &p)
                              { p.primaries.base = agx_base (value); });
          });
    gtk::attach<field_address> (base, id, f.key);
    gtk_widget_set_tooltip_text (base, _ (f.tooltip));
    gtk_box_append (GTK_BOX (page), base);
    toggle (page, "disable_primaries_adjustments");
    pre = _box (page);
    auto *reset = gtk_button_new_with_label (_ ("reset primaries"));
    gtk_widget_set_tooltip_text (
        reset, _ ("reset primaries to a predefined configuration"));
    gtk_box_append (GTK_BOX (pre), reset);
    links.push_back (gtk::connect (
        reset, "clicked",
        [this, reset]
          {
            auto config = [weak = weak_from_this ()] (agx_primaries primaries)
              {
                return [weak, primaries]
                  {
                    if (auto self = weak.lock ())
                      self->change ([&] (agx_settings &p)
                                      { p.primaries = primaries; });
                  };
              };
            popup_menu (
                reset,
                { { _ ("blender-like"), config ({}) },
                  { _ ("smooth"), config (agx_primaries::smooth ()) },
                  { _ ("unmodified"), config (agx_primaries::neutral ()) } });
          }));
    _section (pre, _ ("before tone mapping"));
    colors (pre, false);
    _section (pre, _ ("after tone mapping"));
    auto *buttons = _box (pre, GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_hexpand (toggle (buttons, "completely_reverse_primaries"),
                            true);
    copy = gtk_button_new_with_label (_ ("set from above"));
    gtk_widget_set_tooltip_text (
        copy, _ ("set parameters to completely reverse primaries "
                 "modifications, but allow subsequent editing"));
    gtk_box_append (GTK_BOX (buttons), copy);
    links.push_back (gtk::connect (
        copy, "clicked",
        [this]
          {
            change ([] (agx_settings &p) { p.primaries.set_from_above (); });
          }));
    post = _box (pre);
    slider (post, "master_outset_ratio", 100);
    slider (post, "master_unrotation_ratio", 100);
    colors (post, true);
  }

  GtkWidget *
  build ()
  {
    auto *root = gtk_notebook_new ();
    gtk_widget_add_css_class (root, "operation-tabs");
    auto *tabs = GTK_NOTEBOOK (root);
    auto page = [tabs] (const char *title)
      {
        auto *box = _box ();
        gtk_notebook_append_page (tabs, box, gtk_label_new (title));
        auto *tab = gtk_notebook_get_page (tabs, box);
        g_object_set (tab, "tab-expand", true, "tab-fill", true, nullptr);
        return box;
      };
    auto *main = page (_ ("settings"));
    _section (main, _ ("input exposure range"));
    auto *white = slider (main, "range_white_relative_ev");
    links.push_back (
        picker (white, sample::white, _ ("pick the white point")));
    links.push_back (picker (slider (main, "range_black_relative_ev"),
                             sample::black, _ ("pick the black point")));
    slider (main, "dynamic_range_scaling");
    auto *tune = _box (main, GTK_ORIENTATION_HORIZONTAL);
    gtk::attach<field_address> (tune, id, "auto_tune");
    auto *title = gtk_label_new (_ ("auto tune levels"));
    gtk_label_set_xalign (GTK_LABEL (title), 0);
    gtk_widget_set_hexpand (title, true);
    gtk_box_append (GTK_BOX (tune), title);
    links.push_back (picker (
        tune, sample::both,
        _ ("set black and white relative exposure using the selected area")));
    auto *camera = gtk_button_new_from_icon_name ("camera-photo-symbolic");
    gtk_widget_add_css_class (camera, "flat");
    gtk_widget_set_tooltip_text (
        camera, _ ("read exposure from metadata and exposure module"));
    gtk_box_append (GTK_BOX (tune), camera);
    links.push_back (
        gtk::connect (camera, "clicked", [this] { read_exposure (); }));

    basic = _box (main);
    _section (basic, _ ("basic curve parameters"));
    links.push_back (picker (slider (basic, "curve_pivot_y_linear_output"),
                             sample::output,
                             _ ("pick the pivot and its output")));
    slider (basic, "curve_contrast_around_pivot");
    shoulder_warning
        = warning (slider (basic, "curve_shoulder_power"),
                   _ ("shoulder power cannot be applied, increase contrast or "
                      "pivot target output"));
    toe_warning = warning (slider (basic, "curve_toe_power"),
                           _ ("toe power cannot be applied, increase contrast "
                              "or decrease pivot target output"));
    auto *detail = main;
    if (preference (curve_tab))
      {
        detail = page (_ ("curve"));
        links.push_back (gtk::connect (
            tabs, "switch-page",
            [this, main, detail, tune] (GtkNotebook *, GtkWidget *target)
              {
                auto *parent = gtk_widget_get_parent (basic);
                if ((target == main || target == detail) && target != parent)
                  {
                    auto hold = gtk::hold (basic);
                    gtk_box_remove (GTK_BOX (parent), basic);
                    gtk_box_insert_child_after (GTK_BOX (target), basic,
                                                target == main ? tune
                                                               : nullptr);
                  }
              }));
      }
    curve_controls (detail);
    auto *look = main;
    if (preference (show_look))
      _section (main, _ ("look"));
    else
      look = section (main, look_open);
    for (auto key : { "look_slope", "look_lift", "look_brightness",
                      "look_saturation", "look_original_hue_mix_ratio" })
      slider (look, key);

    primary_controls (page (_ ("primaries")));
    refresh (*c.find (id));
    return root;
  }

  void
  unbind ()
  {
    bound = false;
    clear_reading ();
    links.clear ();
    pivot_picker = {};
    if (graph)
      {
        unbind_input (graph);
        gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (graph), nullptr,
                                        nullptr, nullptr);
      }
    for (auto &[field, w] : sliders)
      bauhaus::set_change (w, {});
    finish (true);
  }
};
}

panel_content
agx_panel (const panel_context &c, instance_id id)
{
  const auto state = std::make_shared<controls> (c, id);
  auto *root = state->build ();
  panel_content result{
    root, [state] { state->unbind (); },
    [state] (const instance &item) { state->refresh (item); },
    state->sliders.at (&slider_spec ("agx", "range_white_relative_ev"))
  };
  auto *book = GTK_NOTEBOOK (root);
  std::vector<tab_fields> pages (gtk_notebook_get_n_pages (book));
  for (const auto key : { "range_white_relative_ev", "range_black_relative_ev",
                          "dynamic_range_scaling" })
    pages.front ().add (state->sliders.at (&slider_spec ("agx", key)));
  pages.back ().add (state->base);
  pages.back ().add (state->switches.at (
      &slider_spec ("agx", "disable_primaries_adjustments")));
  auto names = agx_actions ();
  const std::array compact{ names.front (), names.back () };
  if (pages.size () == 2)
    names = compact;
  bind_tabs (result, c, id, book, { .elements = names }, std::move (pages),
             [] (settings &next, const settings &before, std::string_view key)
               {
                 auto p = next.as<agx_settings> ();
                 const auto &field = slider_spec ("agx", key);
                 if (std::holds_alternative<float> (field.initial))
                   {
                     p = before.as<agx_settings> ();
                     _set_slider (p, field,
                                  display_value (field, next.get (field.key)));
                   }
                 if (p.auto_gamma)
                   p.gamma = agx_curve (p).gamma;
                 next = p;
               });
  return result;
}

panel_content
agx_quick (const panel_context &c, instance_id id)
{
  const auto state = std::make_shared<controls> (c, id);
  auto *root = _box ();
  auto *white = state->slider (root, "range_white_relative_ev");
  auto refresh = [white] (const instance &item)
    {
      bauhaus::set_value (white, item.params.get ("range_white_relative_ev"));
    };
  refresh (*c.find (id));
  return { root, [state] { state->unbind (); }, refresh, white };
}
}
