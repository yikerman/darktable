/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/contrastntexture/settings.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
using settings = contrastntexture_settings;

void
_mask (const paint_context &ctx)
{
  auto *cr = ctx.cr;
  const double size = std::min (ctx.width, ctx.height);
  cairo_translate (cr, (ctx.width - size) * .5, (ctx.height - size) * .5);
  cairo_scale (cr, size, size);
  cairo_arc (cr, .5, .5, .35, 0, 2 * std::numbers::pi);
  cairo_rectangle (cr, 0, 0, 1, 1);
  cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
  cairo_fill (cr);
}

struct panel : std::enable_shared_from_this<panel>
{
  panel_context context;
  instance_id id;
  float side = 4096;
  GtkWidget *graph{};
  struct slider
  {
    const field_spec &field;
    GtkWidget *widget;
    double maximum;
  };
  std::vector<slider> sliders{};
  std::array<GtkToggleButton *, 4> buttons{};
  gtk::connections links{};
  std::optional<gesture> drag{};
  std::optional<contrastntexture_view> view{};
  std::shared_ptr<canvas_claim> claim{};
  bool attached = true;

  panel (const panel_context &ctx, instance_id id) : context (ctx), id (id)
  {
    if (context.original)
      {
        const auto r = context.original->facts.full;
        if (const auto n = std::max (r.width, r.height); n > 1)
          side = float (n);
      }
  }

  void
  draw (const paint_context &ctx) const
  {
    const auto p = attached ? context.find<settings> (id) : std::nullopt;
    if (!p)
      return;
    const texture_pyramid pyramid (side, p->base_detail_level);
    const bool band = view && view->band != texture_band::lowpass;
    const auto lo = band ? -.5f
                         : std::min ({ -.5f, p->gain_coarse, p->gain_medium,
                                       p->gain_fine });
    const auto hi = band ? 1.f
                         : std::max ({ .5f, p->gain_coarse, p->gain_medium,
                                       p->gain_fine });
    const auto pad = .05 * (hi - lo);
    auto *cr = ctx.cr;
    g_autoptr (PangoLayout) layout
        = gtk_widget_create_pango_layout (graph, "-100%");
    int w;
    pango_layout_get_pixel_size (layout, &w, nullptr);
    const double width = ctx.width - w - 10, height = ctx.height - 8;
    if (width < 10 || height < 10)
      return;
    cairo_translate (cr, w + 6, 4);
    const auto x = [&] (int i)
      {
        return width * (p->base_detail_level + i - 1)
               / std::max (1.f, std::log2 (side) - 1);
      };
    const auto y = [&] (float v)
      { return height * (hi + pad - v) / (hi - lo + 2 * pad); };
    for (float value : { lo, 0.f, hi })
      {
        const auto text = std::format ("{:.0f}%", value * 100);
        pango_layout_set_text (layout, text.c_str (), -1);
        int h;
        pango_layout_get_pixel_size (layout, &w, &h);
        cairo_move_to (cr, -3 - w, y (value) - .5 * h);
        pango_cairo_show_layout (cr, layout);
      }

    cairo_rectangle (cr, 0, 0, width, height);
    cairo_clip (cr);
    cairo_set_source_rgba (cr, 0, 0, 0, .18);
    cairo_paint (cr);
    cairo_set_line_width (cr, 1.5);
    cairo_set_source_rgba (cr, ctx.color.red, ctx.color.green, ctx.color.blue,
                           .45);
    cairo_move_to (cr, 0, y (0));
    cairo_line_to (cr, width, y (0));
    cairo_stroke (cr);
    constexpr std::array dash{ 5., 5. };
    cairo_set_dash (cr, dash.data (), 2, 0);
    for (int i = 1; i <= pyramid.last; ++i)
      {
        cairo_move_to (cr, x (i), 0);
        cairo_line_to (cr, x (i), height);
      }
    cairo_stroke (cr);
    cairo_set_dash (cr, nullptr, 0, 0);
    gdk_cairo_set_source_rgba (cr, &ctx.color);
    cairo_set_line_width (cr, view && !band ? 3 : 1.5);
    cairo_move_to (cr, x (0), 0);
    cairo_line_to (cr, x (0), height);
    cairo_stroke (cr);
    cairo_set_line_width (cr, 1.5);
    cairo_set_source_rgb (cr, 1, 1, 1);
    for (int i = 0; i <= pyramid.last; ++i)
      {
        const double at = y (pyramid.gain (i, *p, view ? &*view : nullptr));
        cairo_line_to (cr, x (i), at);
        cairo_line_to (cr, x (i + 1), at);
      }
    cairo_stroke (cr);
  }

  void
  sync () const
  {
    for (unsigned i = 0; i < buttons.size (); ++i)
      gtk_toggle_button_set_active (buttons[i],
                                    view && view->band == texture_band (i));
    gtk_widget_queue_draw (graph);
  }

  void
  stop ()
  {
    view.reset ();
    claim.reset ();
    sync ();
  }

  void
  show (texture_band band)
  {
    const auto *item = context.find (id);
    if (!item || (view && view->band == band))
      return stop ();
    if (context.may_display_mask
        && !context.may_display_mask (
            id,
            _ ("cannot display masks when the blending mask is displayed")))
      return stop ();
    if (!item->enabled
        && context.actions.send (context.editor.id (), set_enabled{ id, true })
               == action_result::rejected)
      return stop ();
    view = { band };
    sync ();
    if (claim)
      return claim->render ();
    const auto weak = weak_from_this ();
    claim = context.take_canvas (
        { .view =
              [weak] (render_options &options)
            {
              if (const auto s = weak.lock ();
                  s && s->view && s->context.find (s->id))
                {
                  options.view = view_of<settings> (s->id, *s->view);
                  options.through = s->id;
                }
            },
          .ended =
              [weak]
            {
              if (const auto s = weak.lock ())
                s->stop ();
            } });
  }

  void
  end (bool cancel)
  {
    if (auto token = std::exchange (drag, {}))
      context.actions.send (token->session, end_drag{ *token, cancel });
  }

  void
  change (const field_spec &field, drag_phase phase, double value)
  {
    const auto session = context.editor.id ();
    if (phase == drag_phase::begin)
      drag = context.actions.begin (session, id);
    else if (phase == drag_phase::update)
      {
        const auto *now = context.find<operation_values> (id);
        if (!now || !drag)
          return;
        auto p = *now;
        p.fields.at (field.key) = float (value / field.display_scale);
        context.actions.send (session,
                              replace_settings{ id, std::move (p), drag });
      }
    else
      end (phase == drag_phase::cancel);
  }

  void
  refresh (const instance &entry)
  {
    if (!attached)
      return;
    if (!entry.enabled && view)
      stop ();
    for (const auto &[field, w, maximum] : sliders)
      bauhaus::set_value (
          w, std::min (display_value (field, entry.params.get (field.key)),
                       maximum));
    gtk_widget_queue_draw (graph);
  }

  void
  unbind ()
  {
    links.clear ();
    stop ();
    for (const auto &s : sliders)
      bauhaus::set_change (s.widget, {});
    attached = false;
    end (true);
  }
};
}

panel_content
contrastntexture_panel (const panel_context &context, instance_id id)
{
  auto owner = std::make_shared<panel> (context, id);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  const auto section = [box] (const char *label)
    {
      gtk_box_append (box, gtk_label_new (label));
      gtk_box_append (box, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
    };
  const auto slider = [&] (const char *key)
    {
      const auto &field = slider_spec (settings::name, key);
      auto range = field_limits (field);
      if (field.key == std::string_view ("base_detail_level"))
        {
          // leave two octaves for the three band centers
          range.max = range.soft_max = std::clamp (
              std::log2 (double (owner->side)) - 3, range.min, range.max);
          range.reset = std::min (range.reset, range.max);
        }
      const double maximum = range.max;
      // below 16 pixels only one base level is available, so the slider is
      // fixed
      if (maximum == range.min)
        range.max = range.soft_max = field.max;
      auto *w = bauhaus::slider (
          _ (field.label), range, range.reset,
          [weak = std::weak_ptr (owner), &field] (drag_phase phase, double v)
            {
              if (const auto s = weak.lock ())
                s->change (field, phase, v);
            });
      gtk_widget_set_sensitive (gtk_widget_get_first_child (w),
                                maximum > range.min);
      gtk_widget_set_tooltip_text (w, _ (field.tooltip));
      gtk::attach<field_address> (w, id, key);
      owner->sliders.emplace_back (field, w, maximum);
      gtk_box_append (box, w);
      return w;
    };
  const auto preview
      = [&] (const char *key, texture_band band, const char *label)
    {
      auto *w = slider (key);
      auto *button = toggle_button (label, _mask);
      gtk_widget_add_css_class (button, "flat");
      gtk_widget_set_valign (button, GTK_ALIGN_START);
      gtk_widget_set_sensitive (button, bool (context.take_canvas));
      gtk_widget_set_margin_end (gtk_widget_get_first_child (w), 0);
      gtk_box_append (GTK_BOX (w), button);
      owner->buttons[unsigned (band)] = GTK_TOGGLE_BUTTON (button);
      owner->links.push_back (gtk::connect (
          button, "clicked", [s = owner.get (), band] { s->show (band); }));
    };
  preview ("base_detail_level", texture_band::lowpass,
           _ ("preview the low pass filter result used for shadows "
              "(blue)/highlights (yellow)"));
  section (_ ("texture"));
  preview ("gain_coarse", texture_band::coarse,
           _ ("preview the size of the coarse details to adjust"));
  preview ("gain_medium", texture_band::medium,
           _ ("preview the size of the medium details to adjust"));
  preview ("gain_fine", texture_band::fine,
           _ ("preview the size of the fine details to adjust"));
  section (_ ("contrast"));
  slider ("gain_highlights");
  slider ("gain_shadows");
  section (_ ("filter settings"));
  slider ("halo_control");
  slider ("noise_bias");

  auto *expander = gtk_expander_new (_ ("show gain graph"));
  auto *frame = gtk_aspect_frame_new (.5, .5, 2, false);
  owner->graph
      = drawing_area (_ ("total gain applied per detail size"), 180, 125,
                      [weak = std::weak_ptr (owner)] (const paint_context &ctx)
                        {
                          if (const auto s = weak.lock ())
                            s->draw (ctx);
                        });
  gtk_widget_set_tooltip_text (
      owner->graph, _ ("total gain applied per detail size.\nsolid vertical "
                       "line: base detail level\ndashed vertical lines: "
                       "filter instances (pyramid levels) in use"));
  gtk_aspect_frame_set_child (GTK_ASPECT_FRAME (frame), owner->graph);
  gtk_expander_set_child (GTK_EXPANDER (expander), frame);
  gtk_box_append (box, expander);
  if (auto *preferences = context.preferences)
    {
      constexpr auto group = "plugins/darkroom/contrastntexture";
      constexpr auto key = "expand_gain_graph";
      gtk_expander_set_expanded (GTK_EXPANDER (expander),
                                 preferences->text (group, key) == "true");
      owner->links.push_back (gtk::connect (
          expander, "notify::expanded",
          [preferences, group, key] (GtkExpander *e)
            {
              preferences->set_text (group, key,
                                     gtk_expander_get_expanded (e) ? "true"
                                                                   : "false");
            }));
    }
  auto *focus = gtk_event_controller_focus_new ();
  owner->links.push_back (
      gtk::connect (focus, "leave", [s = owner.get ()] { s->stop (); }));
  gtk_widget_add_controller (GTK_WIDGET (box), focus);
  owner->links.push_back (
      gtk::connect (box, "unmap", [s = owner.get ()] { s->stop (); }));
  owner->refresh (present (context.find (id)));
  return { GTK_WIDGET (box), [owner] { owner->unbind (); },
           [owner] (const instance &item) { owner->refresh (item); },
           owner->sliders.front ().widget, [owner] { owner->stop (); } };
}
}
