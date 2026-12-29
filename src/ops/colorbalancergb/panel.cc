/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_colorbalancergb_curves_cpu.h"
#include "dt_hl_colorbalancergb_gradient_cpu.h"
#include "dt_hl_colorbalancergb_pick_cpu.h"
#include "ops/colorbalancergb/settings.h"
#include "runtime/analysis.h"
#include "runtime/gamut.h"
#include "runtime/matrix.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt::ops
{
std::span<const panel_element>
colorbalancergb_actions ()
{
  static constexpr std::array tabs{ tab_element ("page/master", N_ ("master")),
                                    tab_element ("page/4 ways", N_ ("4 ways")),
                                    tab_element ("page/masks", N_ ("masks")) };
  return tabs;
}

namespace
{
constexpr auto group = "plugins/darkroom/colorbalancergb";
const setting<int> graph_height{ group, "graphheight", N_ ("luminance ranges"),
                                 200,   100,           300 };
const setting<int> checker_size{
  group, "checker/size", N_ ("checkerboard size"), 8, 2, 32
};
using rgb = std::array<float, 3>;

void
_section (GtkBox *box, const char *title)
{
  gtk_box_append (box, gtk_label_new (title));
  gtk_box_append (box, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
}

std::vector<bauhaus::stop>
_gradient (const slider_profile &profile, float hue)
{
  const auto m = columns (product (
      matrix_of (profile.from_srgb),
      inverse (matrix_of (working_to_lms (DT_COLORSPACE_LIN_REC709)))));
  constexpr int n = 20;
  Halide::Runtime::Buffer<float, 2> colors (n, 3);
  if (dt_hl_colorbalancergb_gradient_cpu (m[0], m[1], m[2], m[3], m[4], m[5],
                                          m[6], m[7], m[8], hue, colors))
    throw std::runtime_error ("cannot paint color balance gradient");
  std::vector<bauhaus::stop> stops;
  for (int i = 0; i < n; ++i)
    stops.push_back (
        { i / double (n - 1),
          profile.encode (colors (i, 0), colors (i, 1), colors (i, 2)) });
  return stops;
}

void
_plot (const paint_context &ctx, const rgb &weights)
{
  Halide::Runtime::Buffer<float, 2> curves (512, 3);
  if (dt_hl_colorbalancergb_curves_cpu (weights[0], weights[1], weights[2],
                                        curves))
    return;
  auto *cr = ctx.cr;
  const double w = ctx.width - 15, h = ctx.height - 23;
  auto *grad = cairo_pattern_create_linear (15, 0, ctx.width, 0);
  cairo_pattern_add_color_stop_rgb (grad, 0, 0, 0, 0);
  cairo_pattern_add_color_stop_rgb (grad, 1, 1, 1, 1);
  cairo_set_source (cr, grad);
  cairo_rectangle (cr, 15, h + 8, w, 11);
  cairo_fill (cr);
  cairo_pattern_destroy (grad);
  for (int i = 0; i < h; i += 6)
    for (int j = 0; j < 12; j += 6)
      {
        const double level = (i + j) % 12 ? .4 : .6;
        cairo_set_source_rgba (cr, level, level, level, i / h);
        cairo_rectangle (cr, j, 4 + i, 6, 6);
        cairo_fill (cr);
      }
  cairo_translate (cr, 15, 4);
  cairo_rectangle (cr, 0, 0, w, h);
  cairo_clip (cr);
  cairo_set_source_rgb (cr, .37, .37, .37);
  cairo_paint (cr);
  cairo_set_line_width (cr, 2);
  for (int c = 0; c < 3; ++c)
    {
      const double level = .5 + c * .25;
      cairo_set_source_rgb (cr, level, level, level);
      for (int i = 0; i < 512; ++i)
        cairo_line_to (cr, i * w / 511, h * (1 - curves (i, c)));
      cairo_stroke (cr);
    }
}

struct controls
{
  panel_context context;
  instance_id id;
  GtkWidget *graph = nullptr, *size = nullptr;
  gtk::connections links{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  std::shared_ptr<canvas_claim> claim{};
  std::array<GtkToggleButton *, 3> masks{};
  std::array<GtkWidget *, 4> hue{}, chroma{};
  slider_profile profile{};
  rgb weights{};
  colorbalancergb_view view{};
  bool updating = false;
  std::optional<int> resizing{};
  int height = context.preferences ? context.preferences->get (graph_height)
                                   : graph_height.initial;

  void
  resize (int n, bool save)
  {
    height = std::clamp (n, graph_height.minimum, graph_height.maximum);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (graph), height);
    if (save && context.preferences)
      context.preferences->set (graph_height, height);
  }

  void
  refresh (const colorbalancergb_settings &p)
  {
    pending.reset ();
    weights = p.mask_parameters ();
    gtk_widget_queue_draw (graph);
    paint_chroma (p);
  }

  void
  paint_chroma (const colorbalancergb_settings &p)
  {
    const std::array hues{ p.global_H, p.shadows_H, p.highlights_H,
                           p.midtones_H };
    for (int i = 0; i < 4; ++i)
      bauhaus::set_gradient (chroma[i], _gradient (profile, hues[i]));
  }

  void
  select (int mask)
  {
    updating = true;
    for (int i = 0; i < 3; ++i)
      gtk_toggle_button_set_active (masks[i], mask == i + 1);
    updating = false;
    view.mask = mask;
  }

  void
  close ()
  {
    pending.reset ();
    claim.reset ();
    select (0);
  }

  void
  toggle (int mask)
  {
    if (updating)
      return;
    const auto *entry = context.find (id);
    if (!entry || !gtk_toggle_button_get_active (masks[mask - 1]))
      return close ();
    if (context.may_display_mask
        && !context.may_display_mask (
            id,
            _ ("cannot display masks when the blending mask is displayed")))
      return close ();
    if (!entry->enabled
        && context.actions.send (context.editor.id (), set_enabled{ id, true })
               == action_result::rejected)
      return close ();
    select (mask);
    if (!claim || !claim->active ())
      claim = context.take_canvas (
          { .view =
                [this] (render_options &o)
              {
                const auto *item = context.find (id);
                if (!item || !item->enabled || !view.mask)
                  return;
                o.view = view_of<colorbalancergb_settings> (id, view);
              },
            .ended = [this] { select (0); } });
    if (claim && claim->active ())
      claim->render ();
    else
      close ();
  }

  void
  pick (GtkWidget *button, const char *key, const char *color)
  {
    if (!context.find (id))
      return;
    context.arm (
        { button, id, measurement_space::working }, pending,
        [this, key, color] (const picked_colors &reading)
          {
            const auto &sample = reading.input;
            const auto *now = context.find<operation_values> (id);
            if (!now)
              return;
            auto values = *now;
            const bool white = std::string_view (key) == "white_fulcrum";
            const auto &v = white ? sample.maximum : sample.mean;
            const auto m = working_to_lms (context.editor.current ()->working);
            rgb picked{};
            Halide::Runtime::Buffer<float, 1> output (picked.data (), 3);
            if (dt_hl_colorbalancergb_pick_cpu (m[0], m[1], m[2], m[3], m[4],
                                                m[5], m[6], m[7], m[8], v[0],
                                                v[1], v[2], output))
              return;
            if (color)
              {
                const bool direct = reading.modifiers & GDK_CONTROL_MASK;
                values.fields.at (key)
                    = std::fmod (picked[2] + (direct ? 360.f : 540.f), 360.f);
                values.fields.at (color) = std::clamp (picked[1], 0.f, 1.f);
              }
            else
              values.fields.at (key)
                  = white ? std::log2 (
                                std::clamp (picked[0], 1.f / 65536, 65536.f))
                          : std::clamp (picked[0], 0.f, 1.f);
            context.actions.send (context.editor.id (),
                                  replace_settings{ id, std::move (values) });
          });
  }

  void
  swatch (GtkBox *box, const char *label, const char *key, rgb &value)
  {
    auto *line = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    auto *caption = gtk_label_new (label);
    gtk_widget_set_hexpand (caption, true);
    gtk_label_set_xalign (GTK_LABEL (caption), 0);
    auto *dialog = gtk_color_dialog_new ();
    gtk_color_dialog_set_with_alpha (dialog, false);
    gtk_color_dialog_set_title (
        dialog, _ ("select color of the checkerboard from a swatch"));
    auto *button
        = GTK_COLOR_DIALOG_BUTTON (gtk_color_dialog_button_new (dialog));
    gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    gtk_box_append (GTK_BOX (line), caption);
    gtk_box_append (GTK_BOX (line), GTK_WIDGET (button));
    gtk_box_append (box, line);
    if (context.preferences)
      {
        GdkRGBA stored;
        if (gdk_rgba_parse (&stored,
                            context.preferences->text (group, key).c_str ()))
          value = { stored.red, stored.green, stored.blue };
      }
    const GdkRGBA initial{ value[0], value[1], value[2], 1 };
    gtk_color_dialog_button_set_rgba (button, &initial);
    links.push_back (gtk::connect (
        button, "notify::rgba",
        [this, key, &value] (GtkColorDialogButton *chosen)
          {
            if (!context.find (id))
              return;
            const auto &c = *gtk_color_dialog_button_get_rgba (chosen);
            value = { c.red, c.green, c.blue };
            if (context.preferences)
              {
                g_autofree auto *str = gdk_rgba_to_string (&c);
                context.preferences->set_text (group, key, str);
              }
            if (claim)
              claim->render ();
          }));
  }
};
}

panel_content
colorbalancergb_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto state = std::make_shared<controls> (context, id);
  auto *s = state.get ();
  std::vector<tab_fields> pages;
  auto *book = GTK_NOTEBOOK (gtk_notebook_new ());
  gtk_widget_add_css_class (GTK_WIDGET (book), "operation-tabs");
  gtk_notebook_set_show_border (book, false);
  gtk_box_append (GTK_BOX (panel.widget), GTK_WIDGET (book));
  const auto page = [&] (const char *title, const char *tip)
    {
      pages.emplace_back ();
      auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
      auto *tab = gtk_label_new (title);
      gtk_widget_set_tooltip_text (tab, tip);
      gtk_notebook_append_page (book, body, tab);
      g_object_set (gtk_notebook_get_page (book, body), "tab-expand", TRUE,
                    "tab-fill", TRUE, nullptr);
      return GTK_BOX (body);
    };
  auto *box = page (_ ("master"), _ ("global grading"));
  const auto move = [&] (const char *key)
    {
      auto *w = field_control (panel, key);
      pages.back ().add (w);
      auto keep = gtk::hold (w);
      gtk_box_remove (GTK_BOX (panel.widget), w);
      gtk_box_append (box, w);
      return w;
    };
  const auto picker = [&] (const char *key, const char *color = nullptr)
    {
      auto *slider = move (key);
      auto *button = bauhaus::add_picker (
          slider, color ? _ ("pick opposite color from image\nctrl+click to "
                             "pick selected color")
                        : _ ("pick luminance from image"));
      gtk_widget_set_sensitive (button, bool (context.pick_area));
      if (context.pick_area)
        s->links.push_back (
            gtk::connect (button, "clicked", [s, key, color, button]
                            { s->pick (button, key, color); }));
      return slider;
    };
  move ("hue_angle");
  move ("vibrance");
  move ("contrast");
  _section (box, _ ("linear chroma grading"));
  for (const auto *key : { "chroma_global", "chroma_shadows",
                           "chroma_midtones", "chroma_highlights" })
    move (key);
  _section (box, _ ("perceptual saturation grading"));
  for (const auto *key : { "saturation_global", "saturation_shadows",
                           "saturation_midtones", "saturation_highlights" })
    move (key);
  _section (box, _ ("perceptual brilliance grading"));
  for (const auto *key : { "brilliance_global", "brilliance_shadows",
                           "brilliance_midtones", "brilliance_highlights" })
    move (key);
  box = page (_ ("4 ways"), _ ("selective color grading"));
  const auto hues = _gradient (s->profile, -1);
  const auto way = [&] (int i, const char *title, const char *lum,
                        const char *hue, const char *color)
    {
      _section (box, title);
      bauhaus::set_gradient (move (lum),
                             { { 0, { 0, 0, 0, 1 } }, { 1, { 1, 1, 1, 1 } } });
      s->hue[i] = picker (hue, color);
      bauhaus::set_gradient (s->hue[i], hues);
      s->chroma[i] = move (color);
    };
  way (0, _ ("global offset"), "global_Y", "global_H", "global_C");
  way (1, _ ("shadows lift"), "shadows_Y", "shadows_H", "shadows_C");
  way (2, _ ("highlights gain"), "highlights_Y", "highlights_H",
       "highlights_C");
  way (3, _ ("power"), "midtones_Y", "midtones_H", "midtones_C");

  box = page (_ ("masks"), _ ("isolate luminances"));
  move ("saturation_formula");
  _section (box, _ ("luminance ranges"));
  s->graph = drawing_area (_ ("luminance ranges"), 130, s->height,
                           [state] (const paint_context &ctx)
                             { _plot (ctx, state->weights); });
  gtk_box_append (box, s->graph);
  bind_input (
      s->graph,
      { .drag =
            [s] (drag_phase phase, pointer_sample p)
          {
            if (phase == drag_phase::begin && p.y >= s->height - 5)
              s->resizing = s->height;
            if (!s->resizing)
              return;
            if (phase == drag_phase::update)
              s->resize (std::lround (p.y) + 2, false);
            if (phase == drag_phase::cancel || phase == drag_phase::end)
              {
                s->resize (phase == drag_phase::cancel ? *s->resizing
                                                       : s->height,
                           phase == drag_phase::end);
                s->resizing.reset ();
              }
          },
        .motion =
            [s] (pointer_sample p)
          {
            gtk_widget_set_cursor_from_name (
                s->graph, p.y >= s->height - 5 ? "ns-resize" : nullptr);
          },
        .scroll =
            [s] (pointer_sample p, double, double dy)
          {
            if (p.modifiers != (GDK_SHIFT_MASK | GDK_ALT_MASK))
              return false;
            s->resize (s->height + int (dy), true);
            return true;
          } });
  const auto mask = [&] (int n, const char *key, const char *label)
    {
      auto *slider = move (key);
      auto *button = toggle_button (
          label,
          [] (const paint_context &ctx)
            {
              cairo_rectangle (ctx.cr, 0, 0, 16, 16);
              cairo_arc (ctx.cr, 8, 8, 6, 0, 2 * G_PI);
              cairo_set_fill_rule (ctx.cr, CAIRO_FILL_RULE_EVEN_ODD);
              cairo_fill (ctx.cr);
            });
      gtk_widget_add_css_class (button, "flat");
      gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
      auto *body = gtk_widget_get_first_child (slider);
      gtk_widget_set_size_request (button, gtk_widget_get_margin_end (body),
                                   -1);
      gtk_widget_set_margin_end (body, 0);
      gtk_box_append (GTK_BOX (slider), button);
      s->masks[n - 1] = GTK_TOGGLE_BUTTON (button);
      gtk_widget_set_sensitive (button, bool (context.take_canvas));
      if (context.take_canvas)
        s->links.push_back (
            gtk::connect (button, "toggled", [s, n] { s->toggle (n); }));
    };
  mask (1, "shadows_weight",
        _ ("display the shadows mask over a checkerboard"));
  mask (2, "mask_gray_fulcrum",
        _ ("display the mid-tones mask over a checkerboard"));
  mask (3, "highlights_weight",
        _ ("display the highlights mask over a checkerboard"));
  _section (box, _ ("threshold"));
  picker ("white_fulcrum");
  picker ("gray_fulcrum");
  _section (box, _ ("mask preview settings"));
  s->swatch (box, _ ("checkerboard color 1"), "checker1", s->view.first);
  s->swatch (box, _ ("checkerboard color 2"), "checker2", s->view.second);
  if (context.preferences)
    s->view.size = context.preferences->get (checker_size);
  s->size = bauhaus::slider (
      _ (checker_size.label),
      { .min = 2, .max = 32, .step = 1, .reset = 8, .suffix = _ (" px") },
      s->view.size,
      [s] (drag_phase phase, double value)
        {
          if (phase == drag_phase::begin || !s->context.find (s->id))
            return;
          s->view.size = std::lround (value);
          if (phase == drag_phase::end && s->context.preferences)
            s->context.preferences->set (checker_size, s->view.size);
          if (s->claim)
            s->claim->render ();
        });
  gtk_box_append (box, s->size);
  s->links.push_back (
      gtk::connect (panel.widget, "unmap", [s] { s->close (); }));
  auto *focus = gtk_event_controller_focus_new ();
  s->links.push_back (gtk::connect (focus, "leave",
                                    [s]
                                      {
                                        if (s->claim)
                                          s->close ();
                                      }));
  gtk_widget_add_controller (panel.widget, focus);
  s->refresh (present (context.find<colorbalancergb_settings> (id)));
  panel.refresh
      = [refresh = std::move (panel.refresh), state] (const instance &item)
    {
      refresh (item);
      if (!item.enabled)
        state->close ();
      state->refresh (item.params.as<colorbalancergb_settings> ());
    };
  panel.display = [state] (const slider_profile &profile)
    {
      state->profile = profile;
      const auto hues = _gradient (profile, -1);
      for (auto *control : state->hue)
        bauhaus::set_gradient (control, hues);
      if (auto current
          = state->context.find<colorbalancergb_settings> (state->id))
        state->paint_chroma (*current);
    };
  panel.zoom = [state] (double scale)
    {
      // close-up doubles the checker with the photo (develop.c:3597-3609)
      const float factor
          = scale < 2
                ? scale
                : std::min (2, gtk_widget_get_scale_factor (state->graph));
      if (std::exchange (state->view.scale, factor) != factor && state->claim)
        state->claim->render ();
    };
  panel.unbind = [unbind = std::move (panel.unbind), state]
    {
      state->links.clear ();
      state->close ();
      unbind_input (state->graph);
      bauhaus::set_change (state->size, {});
      unbind ();
    };
  pages.back ().extra = [s] { bauhaus::reset (s->size); };
  bind_tabs (panel, context, id, book,
             { .elements = colorbalancergb_actions () }, std::move (pages));
  return panel;
}
}
