/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "panel.hpp"
#include "runtime/frame_output.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
toneequal_actions ()
{
  static constexpr std::array tabs{
    tab_element ("page/simple", N_ ("simple")),
    tab_element ("page/advanced", N_ ("advanced")),
    tab_element ("page/masking", N_ ("masking"))
  };
  return tabs;
}

namespace
{
constexpr double circle = 2 * std::numbers::pi;
const setting<int> page{
  "plugins/darkroom/toneequal", "gui_page", N_ ("tone equalizer page"), 0, 0, 2
};

struct plot
{
  static constexpr int inset = 19;
  double w, h;
  plot (int width, int height)
      : w (std::max (1, width - 2 * inset)),
        h (std::max (1, height - 2 * inset))
  {
  }
  double
  ev (double x) const
  {
    return std::clamp ((x - inset) * 8 / w - 8., -8., 0.);
  }
  double
  x (double v) const
  {
    return (v + 8) * w / 8;
  }
  double
  y (double v) const
  {
    return (.5 - v / 4) * h;
  }
};

static void
_background (cairo_t *cr, plot box)
{
  cairo_translate (cr, plot::inset, plot::inset);
  for (bool horizontal : { true, false })
    {
      auto *gradient = cairo_pattern_create_linear (0, horizontal ? 0 : box.h,
                                                    horizontal ? box.w : 0, 0);
      cairo_pattern_add_color_stop_rgb (gradient, 0, 0, 0, 0);
      cairo_pattern_add_color_stop_rgb (gradient, 1, 1, 1, 1);
      cairo_set_source (cr, gradient);
      cairo_pattern_destroy (gradient);
      if (horizontal)
        cairo_rectangle (cr, 0, box.h + 6, box.w, 11);
      else
        cairo_rectangle (cr, -17, 0, 11, box.h);
      cairo_fill (cr);
    }
  cairo_set_source_rgb (cr, .36, .36, .36);
  cairo_rectangle (cr, 0, 0, box.w, box.h);
  cairo_fill (cr);
  cairo_set_line_width (cr, .5);
  cairo_set_font_size (cr, 12);
  for (int i = 0; i <= 8; ++i)
    {
      const double x = box.w * i / 8, y = box.h * i / 8;
      cairo_set_source_rgb (cr, .15, .15, .15);
      cairo_move_to (cr, x, 0);
      cairo_line_to (cr, x, box.h);
      cairo_move_to (cr, 0, y);
      cairo_line_to (cr, box.w, y);
      cairo_stroke (cr);
      cairo_set_source_rgb (cr, 1, 1, 1);
      cairo_move_to (cr, x - 9, -6);
      cairo_show_text (cr, std::format ("{:+}", i - 8).c_str ());
      if (i % 2 == 0)
        {
          cairo_move_to (cr, box.w + 1, y + 4);
          cairo_show_text (cr, std::format ("{:+}", 2 - i / 2).c_str ());
        }
    }
  cairo_move_to (cr, 0, box.h / 2);
  cairo_line_to (cr, box.w, box.h / 2);
  cairo_stroke (cr);
}

static void
_histogram (cairo_t *cr, plot box, const toneequal_reading &r)
{
  const auto &hist = r.histogram;
  const double max = std::max (1, std::ranges::max (hist));
  cairo_set_source_rgba (cr, .1, .1, .1, .55);
  cairo_move_to (cr, 0, box.h);
  for (int i = 0; i < 256; ++i)
    cairo_line_to (cr, i * box.w / 255, (1 - .96 * hist[i] / max) * box.h);
  cairo_line_to (cr, box.w, box.h);
  cairo_fill (cr);
  cairo_set_source_rgb (cr, .75, .5, 0);
  for (bool left : { true, false })
    if (left ? r.low < -7.9f : r.high > -.1f)
      {
        const double x = left ? 18 : box.w - 18;
        cairo_move_to (cr, x, 6);
        cairo_line_to (cr, x + 10, 25);
        cairo_line_to (cr, x - 10, 25);
        cairo_fill (cr);
        cairo_save (cr);
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_move_to (cr, x - 2, 23);
        cairo_show_text (cr, "!");
        cairo_restore (cr);
      }
}

struct panel
{
  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr, *mask = nullptr;
  std::array<GtkWidget *, 4> filters{};
  GtkWidget *contrast = nullptr;
  std::optional<gesture> editing{};
  std::optional<double> hover{};
  double last_y = 0;
  std::optional<typed_settings> reading{};
  toneequal_probe probe{};
  std::optional<pointer_sample> position{};
  std::optional<float> spot{};
  std::uint64_t generation = 0;
  std::shared_ptr<canvas_claim> claim{};
  gtk::connections links{};

  bool
  enable ()
  {
    const auto *item = context.find (id);
    if (!item)
      return false;
    if (item->enabled)
      return true;
    context.actions.send (context.editor.id (), set_enabled{ id, true });
    return false;
  }

  void
  replace (const toneequal_settings &p)
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ id, p, editing });
  }

  void
  sync (const instance &item)
  {
    const auto p = item.params.as<toneequal_settings> ();
    const bool filter = p.details != toneequal_filter::none;
    for (auto *widget : filters)
      gtk_widget_set_visible (widget, filter);
    gtk_widget_set_visible (contrast, filter && !p.averaged ());
    if (!item.enabled)
      gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (mask), false);
    gtk_widget_queue_draw (area);
  }

  void
  automatic (bool adjust_contrast)
  {
    if (enable () && reading)
      if (auto p = context.find<toneequal_settings> (id))
        replace (toneequal_auto (*p, reading->as<toneequal_reading> (),
                                 adjust_contrast));
  }

  void
  paint (const paint_context &ctx) const
  {
    const auto *item = context.find (id);
    if (!item)
      return;
    const auto p = item->params.as<toneequal_settings> ();
    const toneequal_curve curve (p);
    auto *cr = ctx.cr;
    const plot box (ctx.width, ctx.height);
    _background (cr, box);
    if (item->enabled && reading)
      _histogram (cr, box, reading->as<toneequal_reading> ());
    const auto height = [&] (double ev)
      { return box.y (std::log2 (std::clamp (curve (ev), .25, 4.))); };
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_set_line_width (cr, 3);
    for (int i = 0; i < 256; ++i)
      cairo_line_to (cr, i * box.w / 255, height (i * 8. / 255 - 8));
    cairo_stroke (cr);
    for (int i = 0; i < 9; ++i)
      {
        const double x = box.x (i - 8), y = box.y (p.bands[i]);
        cairo_set_source_rgb (cr, .5, .5, .5);
        cairo_set_line_width (cr, 6);
        cairo_move_to (cr, x, box.h / 2);
        cairo_line_to (cr, x, y);
        cairo_stroke (cr);
        const bool active
            = std::abs (hover.value_or (spot.value_or (10)) - (i - 8)) < .45;
        cairo_arc (cr, x, y, 4, 0, circle);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_set_line_width (cr, 3);
        cairo_stroke_preserve (cr);
        if (!active)
          cairo_set_source_rgb (cr, .36, .36, .36);
        cairo_fill (cr);
      }
    if (hover && item->enabled)
      {
        cairo_set_line_width (cr, 1.5);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_arc (cr, box.x (*hover), height (*hover),
                   std::exp2 (p.smoothing * .5) * box.w / 8, 0, circle);
        cairo_stroke (cr);
      }
    if (spot && item->enabled)
      {
        const auto x = box.x (std::clamp (*spot, -8.f, 0.f));
        if (*spot > 0 || *spot < -8)
          cairo_set_source_rgb (cr, .75, .5, 0);
        else
          cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_set_line_width (cr, 1.5);
        cairo_move_to (cr, x, 0);
        cairo_line_to (cr, x, box.h);
        cairo_stroke (cr);
      }
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    const plot box (gtk_widget_get_width (area), gtk_widget_get_height (area));
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (area);
        if (enable ())
          editing = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (editing && hover && p.y != last_y)
          if (auto settings = context.find<toneequal_settings> (id))
            replace (toneequal_adjust (
                *settings, *hover,
                std::clamp (4 * (last_y - p.y) / box.h, -4., 4.)));
      }
    else if (const auto token = std::exchange (editing, {}))
      context.actions.send (context.editor.id (),
                            end_drag{ *token, phase == drag_phase::cancel });
    last_y = p.y;
    hover = box.ev (p.x);
    gtk_widget_queue_draw (area);
  }

  void
  clear_spot ()
  {
    ++generation;
    spot.reset ();
    position.reset ();
    gtk_widget_queue_draw (area);
    if (claim)
      claim->redraw ();
  }

  void
  stop ()
  {
    claim.reset ();
    clear_spot ();
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (mask), false);
  }

  std::optional<float>
  sample (pointer_sample p, const canvas_frame &frame) const
  {
    if (!reading
        || frame.image->request->closure.root != context.editor.current ())
      return {};
    const auto &reports = frame.image->frame->readings;
    const auto report = reports.find (id);
    const auto &accepted = reading->as<toneequal_reading> ();
    if (report == reports.end ()
        || &report->second.as<toneequal_reading> () != &accepted
        || !accepted.spot)
      return {};
    const auto projection = frame.project (id);
    if (!projection)
      return {};
    return accepted.spot (
        projection->reverse (frame.map.reverse ({ p.x, p.y })));
  }

  bool
  scroll (pointer_sample p, double dy, const canvas_frame &frame)
  {
    if (dy == 0 || !claim || !claim->active ())
      return false;
    if (!enable ())
      return true;
    if (!probe)
      spot = sample (p, frame);
    if (spot)
      if (auto settings = context.find<toneequal_settings> (id))
        {
          const float step = p.modifiers == GDK_SHIFT_MASK     ? 1.f
                             : p.modifiers == GDK_CONTROL_MASK ? .1f
                                                               : .25f;
          replace (toneequal_adjust (*settings, *spot, dy < 0 ? step : -step));
        }
    return true;
  }

  void
  overlay (GtkSnapshot *snapshot) const
  {
    if (!position || !spot)
      return;
    const auto p = context.find<toneequal_settings> (id);
    if (!p)
      return;
    const auto gain = std::clamp (
        toneequal_curve (*p) (std::clamp (*spot, -8.f, 0.f)), .25, 4.);
    const auto x = position->x, y = position->y;
    graphene_rect_t bounds;
    graphene_rect_init (&bounds, x - 45, y - 27, 90, 80);
    auto *cr = gtk_snapshot_append_cairo (snapshot, &bounds);
    cairo_translate (cr, x, y);
    for (bool inner : { false, true })
      {
        const double level = std::exp2 (*spot) * (inner ? gain : 1);
        const double shade = std::pow (level, 1. / 2.2);
        cairo_set_source_rgb (cr, shade, shade, shade);
        cairo_arc (cr, 0, 0, inner ? 10 : 17, 0, circle);
        cairo_fill_preserve (cr);
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_stroke (cr);
      }
    const double start = -circle / 4,
                 end = start + circle / 8 * std::log2 (gain);
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_arc (cr, 0, 0, 20, std::min (start, end), std::max (start, end));
    cairo_stroke (cr);
    cairo_move_to (cr, -24, 37);
    cairo_set_font_size (cr, 12);
    cairo_text_path (cr, std::format ("{:+.1f} EV", *spot).c_str ());
    cairo_set_source_rgb (cr, 0, 0, 0);
    cairo_stroke_preserve (cr);
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_fill (cr);
    cairo_destroy (cr);
  }
};

static void
_take (const std::shared_ptr<panel> &state)
{
  if (!state->context.take_canvas || (state->claim && state->claim->active ()))
    return;
  const std::weak_ptr<panel> weak = state;
  state->claim = state->context.take_canvas (
      { .hover =
            [weak] (std::optional<pointer_sample> p, const canvas_frame &frame)
          {
            const auto s = weak.lock ();
            if (!s)
              return;
            s->clear_spot ();
            if (!p)
              return;
            if (s->claim)
              s->claim->hint (_ ("scroll over image to change tone exposure\n"
                                 "shift+scroll for large steps; "
                                 "ctrl+scroll for small steps"));
            if (!s->probe)
              {
                s->spot = s->sample (*p, frame);
                s->position = p;
                return;
              }
            const auto projection = frame.project (s->id);
            if (!projection || !s->context.find (s->id))
              return;
            const auto point
                = projection->reverse (frame.map.reverse ({ p->x, p->y }));
            s->probe (point,
                      [weak, p, version = s->generation] (float ev)
                        {
                          const auto current = weak.lock ();
                          if (current && current->generation == version
                              && current->context.find (current->id))
                            {
                              current->spot = ev;
                              current->position = p;
                              gtk_widget_queue_draw (current->area);
                              if (current->claim)
                                current->claim->redraw ();
                            }
                        });
          },
        .scroll =
            [weak] (pointer_sample p, double, double dy,
                    const canvas_frame &frame)
          {
            auto s = weak.lock ();
            return s && s->scroll (p, dy, frame);
          },
        .overlay =
            [weak] (GtkSnapshot *snapshot, const canvas_frame &)
          {
            if (auto s = weak.lock ())
              s->overlay (snapshot);
          },
        .view =
            [weak] (render_options &o)
          {
            if (auto s = weak.lock ();
                s
                && gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (s->mask)))
              if (const auto *item = s->context.find (s->id);
                  item && item->enabled)
                o.view = view_of<toneequal_settings> (s->id,
                                                      toneequal_view{ true });
          },
        .ended =
            [weak]
          {
            if (auto s = weak.lock ())
              s->stop ();
          } });
}

static void
_wand (const paint_context &ctx)
{
  auto *cr = ctx.cr;
  cairo_set_line_width (cr, 3);
  cairo_move_to (cr, 4, 4);
  cairo_line_to (cr, 15, 15);
  cairo_stroke (cr);
  cairo_set_line_width (cr, 1);
  for (double x : { 3., 12. })
    {
      cairo_move_to (cr, x - 3, 15 - x);
      cairo_line_to (cr, x + 3, 15 - x);
      cairo_move_to (cr, x, 12 - x);
      cairo_line_to (cr, x, 18 - x);
    }
  cairo_stroke (cr);
}
}

void
toneequal_preview (GtkWidget *widget, std::optional<toneequal_reading> reading,
                   toneequal_probe probe)
{
  if (const auto *binding = gtk::attached<std::shared_ptr<panel>> (widget))
    {
      const auto &s = *binding;
      s->clear_spot ();
      s->reading = reading
                       ? std::optional (typed_settings (std::move (*reading)))
                       : std::nullopt;
      s->probe = std::move (probe);
      if (s->probe && gtk_widget_get_mapped (widget))
        _take (s);
    }
}

panel_content
toneequal_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  auto *widget = fields.widget;
  const auto state = std::make_shared<panel> (panel{ context, id });
  gtk::attach<std::shared_ptr<panel>> (widget, state);
  auto *tabs = GTK_NOTEBOOK (gtk_notebook_new ());
  gtk_widget_add_css_class (GTK_WIDGET (tabs), "operation-tabs");
  gtk_notebook_set_show_border (tabs, false);
  const auto tab = [&] (const char *name)
    {
      auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
      auto *title = gtk_label_new (name);
      gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
      gtk_widget_set_tooltip_text (title, name);
      gtk_notebook_append_page (tabs, box, title);
      g_object_set (gtk_notebook_get_page (tabs, box), "tab-expand", true,
                    nullptr);
      return GTK_BOX (box);
    };
  std::vector<tab_fields> pages (3);
  auto *simple = tab (_ ("simple"));
  auto *advanced = tab (_ ("advanced"));
  auto *masking = tab (_ ("masking"));
  const auto move = [&] (GtkBox *destination, GtkWidget *control)
    {
      auto keep = gtk::hold (control);
      gtk_box_remove (GTK_BOX (widget), control);
      gtk_box_append (destination, control);
    };
  for (const auto *key :
       { "noise", "ultra_deep_blacks", "deep_blacks", "blacks", "shadows",
         "midtones", "highlights", "whites", "speculars" })
    {
      auto *slider = field_control (fields, key);
      pages[0].add (slider);
      move (simple, slider);
    }
  auto *area = drawing_area (_ ("tone equalizer graph"), 0, 224,
                             [state] (const paint_context &ctx)
                               { state->paint (ctx); });
  state->area = area;
  gtk::attach<field_address> (area, id, "graph");
  gtk_widget_set_focusable (area, true);
  gtk_widget_set_tooltip_text (area, _ ("double-click to reset the curve"));
  gtk_widget_set_vexpand (area, true);
  gtk_box_append (advanced, area);
  auto *smoothing = field_control (fields, "smoothing");
  move (advanced, smoothing);
  // the graph's custom smoothing control has no changed marker
  pages[1].controls.push_back ({ "smoothing", smoothing, false });
  for (bool contrast : { false, true })
    {
      auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
      auto *slider = field_control (fields, contrast ? "contrast_boost"
                                                     : "exposure_boost");
      auto *button
          = icon_button (contrast ? _ ("auto-adjust the contrast")
                                  : _ ("auto-adjust the average exposure"),
                         _wand);
      auto *body = gtk_widget_get_first_child (slider);
      gtk_widget_set_size_request (button, gtk_widget_get_margin_end (body),
                                   -1);
      gtk_widget_set_margin_end (body, 0);
      gtk_widget_add_css_class (button, "flat");
      gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
      gtk_widget_set_hexpand (slider, true);
      pages[1].add (slider);
      move (GTK_BOX (row), slider);
      gtk_box_append (GTK_BOX (row), button);
      gtk_box_append (advanced, row);
      if (contrast)
        {
          state->contrast = row;
          g_object_bind_property (row, "visible", slider, "visible",
                                  G_BINDING_SYNC_CREATE);
        }
      state->links.push_back (
          gtk::connect (button, "clicked",
                        [state, contrast] { state->automatic (contrast); }));
    }
  for (const char *key : { "method", "details", "iterations", "blending",
                           "feathering", "quantization" })
    {
      auto *control = field_control (fields, key);
      pages[2].add (control);
      move (masking, control);
    }
  state->filters = { field_control (fields, "iterations"),
                     field_control (fields, "blending"),
                     field_control (fields, "feathering"),
                     field_control (fields, "quantization") };
  gtk_box_append (GTK_BOX (widget), GTK_WIDGET (tabs));
  if (context.preferences)
    {
      gtk_notebook_set_current_page (tabs, context.preferences->get (page));
      state->links.push_back (
          gtk::connect (tabs, "notify::page",
                        [state, tabs]
                          {
                            state->context.preferences->set (
                                page, gtk_notebook_get_current_page (tabs));
                          }));
    }
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  auto *label = gtk_label_new (_ ("display exposure mask"));
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (label, true);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_box_append (row, label);
  state->mask = toggle_button (
      _ ("display exposure mask"),
      [] (const paint_context &ctx)
        {
          const double size = std::min (ctx.width, ctx.height);
          cairo_translate (ctx.cr, (ctx.width - size) / 2,
                           (ctx.height - size) / 2);
          cairo_rectangle (ctx.cr, 0, 0, size, size);
          cairo_arc (ctx.cr, size / 2, size / 2, .35 * size, 0, circle);
          cairo_set_fill_rule (ctx.cr, CAIRO_FILL_RULE_EVEN_ODD);
          cairo_fill (ctx.cr);
        });
  gtk_widget_add_css_class (state->mask, "flat");
  gtk_widget_set_sensitive (state->mask, bool (context.take_canvas));
  gtk_box_append (row, state->mask);
  gtk_box_append (GTK_BOX (widget), GTK_WIDGET (row));
  state->links.push_back (gtk::connect (
      state->mask, "toggled",
      [state]
        {
          if (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (state->mask)))
            {
              if (state->context.may_display_mask
                  && !state->context.may_display_mask (
                      state->id, _ ("cannot display masks when the blending "
                                    "mask is displayed")))
                return state->stop ();
              state->enable ();
              _take (state);
            }
          if (state->claim)
            state->claim->render ();
        }));
  state->links.push_back (
      gtk::connect (widget, "unmap", [state] { state->stop (); }));
  bind_input (
      area,
      { .drag = [state] (auto phase, auto p) { state->drag (phase, p); },
        .motion =
            [state] (auto p)
          {
            state->hover = plot (gtk_widget_get_width (state->area),
                                 gtk_widget_get_height (state->area))
                               .ev (p.x);
            gtk_widget_queue_draw (state->area);
          },
        .leave =
            [state]
          {
            state->hover.reset ();
            gtk_widget_queue_draw (state->area);
          },
        .double_click =
            [state] (auto)
          {
            if (auto p = state->context.find<toneequal_settings> (state->id))
              {
                p->bands = {};
                state->replace (*p);
              }
          } });
  state->sync (present (context.find (id)));
  fields.refresh
      = [state, refresh = std::move (fields.refresh)] (const instance &item)
    {
      refresh (item);
      state->sync (item);
    };
  fields.focus = [state] (bool active)
    {
      if (active)
        _take (state);
      else
        state->stop ();
    };
  fields.reset = [state] { state->stop (); };
  fields.unbind = [state, widget, unbind = std::move (fields.unbind)]
    {
      state->links.clear ();
      state->stop ();
      state->probe = {};
      state->reading.reset ();
      unbind_input (state->area);
      gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (state->area), nullptr,
                                      nullptr, nullptr);
      gtk::detach<std::shared_ptr<panel>> (widget);
      unbind ();
    };
  fields.reading = [state] (const typed_settings *value)
    {
      state->clear_spot ();
      state->reading = value ? std::optional (*value) : std::nullopt;
      state->probe = {};
    };
  bind_tabs (fields, context, id, tabs, { .elements = toneequal_actions () },
             std::move (pages));
  return fields;
}
}
