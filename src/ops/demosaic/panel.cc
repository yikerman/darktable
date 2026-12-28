/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/capture.h"
#include "ops/demosaic/settings.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/module_defaults.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/typed_panel.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
using s = demosaic_settings;

const setting<int> crossover{ "plugins/darkroom/demosaic",
                              "fdc_xover_iso",
                              N_ ("crossover ISO for X-Trans FDC demosaicing"),
                              s{}.fdc_iso,
                              0,
                              10000000 };

std::vector<bauhaus::option>
_choices (const field_spec &field)
{
  std::vector<bauhaus::option> result;
  for (const auto *label : field.choices)
    result.push_back ({ int (result.size ()), _ (label) });
  return result;
}

const char *
_method_hint (input_kind kind)
{
  if (kind == input_kind::xtrans)
    return _ ("X-Trans sensor demosaicing method, Markesteijn 3-pass and "
              "frequency domain chroma are slow.\ndual demosaicers increase "
              "processing time by blending a VNG variant in a second pass");
  if (kind == input_kind::monochrome)
    return _ ("monochrome sensor demosaicing methods");
  if (kind == input_kind::four_color)
    return _ ("Bayer4 sensor demosaicing methods");
  return _ ("Bayer sensor demosaicing method, PPG and RCD are fast, AMaZE "
            "and LMMSE are slow.\nLMMSE is suited best for high ISO images.\n"
            "VNG4 is good in rare cases avoiding maze patterns.\ndual "
            "demosaicers increase processing time by blending a VNG variant "
            "in a second pass");
}

void
_append (GtkWidget *slider, GtkWidget *button)
{
  gtk_widget_add_css_class (button, "flat");
  gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_end (gtk_widget_get_first_child (slider), 0);
  gtk_box_append (GTK_BOX (slider), button);
}

void
_square (const paint_context &ctx)
{
  const int side = std::min (ctx.width, ctx.height);
  cairo_translate (ctx.cr, (ctx.width - side) / 2., (ctx.height - side) / 2.);
  cairo_scale (ctx.cr, side, side);
}

void
_bind_switch (GtkWidget *row, GtkWidget *widget, const panel_context &context,
              instance_id id)
{
  auto *button = GTK_CHECK_BUTTON (widget);
  const auto set = [button] (bool active)
    {
      gtk_check_button_set_active (button, active);
      return true;
    };
  bind_input (
      row, { .click =
                 [set, button, id,
                  apply = context.automatic] (pointer_sample point, int count)
               {
                 gtk_widget_grab_focus (GTK_WIDGET (button));
                 if (count != 2)
                   set (!gtk_check_button_get_active (button));
                 else if (!(point.modifiers == GDK_CONTROL_MASK && apply
                            && apply (id, "sharpen")))
                   set (s{}.sharpen);
               },
             .scroll =
                 [set, widget] (pointer_sample, double dx, double dy)
               {
                 gtk_widget_grab_focus (widget);
                 return set (std::abs (dx) > std::abs (dy) ? dx > 0 : dy < 0);
               },
             .capture = true,
             .discrete = true });
  bind_input (widget,
              { .key =
                    [set, button] (guint key, GdkModifierType modifiers)
                  {
                    if (modifiers)
                      return false;
                    switch (key)
                      {
                      case GDK_KEY_Up:
                      case GDK_KEY_KP_Up:
                      case GDK_KEY_Right:
                      case GDK_KEY_KP_Right:
                        return set (true);
                      case GDK_KEY_Down:
                      case GDK_KEY_KP_Down:
                      case GDK_KEY_Left:
                      case GDK_KEY_KP_Left:
                        return set (false);
                      case GDK_KEY_Return:
                      case GDK_KEY_KP_Enter:
                        return set (!gtk_check_button_get_active (button));
                      default:
                        return false;
                      }
                  },
                .capture = true });
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  input_kind kind;
  s last;
  gtk::connections links{};
  GtkToggleButton *active = nullptr;
  demosaic_mask mask{};
  std::shared_ptr<canvas_claim> claim{};
  std::function<void ()> cancel{};
  std::shared_ptr<const valid_edit> pending{};
  bool rendering = false;
  bool bound = true;

  controls (const panel_context &c, instance_id id)
      : context (c), id (id), kind (c.editor.current ()->input.kind),
        last (present (c.find<s> (id)))
  {
  }

  GtkWidget *
  method (reconstruction reset)
  {
    const auto &field = slider_spec (s::name, "method");
    auto options = _choices (field);
    std::erase_if (options, [this] (const bauhaus::option &o)
                     { return !s{ reconstruction (o.id) }.valid (kind); });
    if (kind == input_kind::monochrome)
      options.front ().label = _ ("Monochrome");
    auto *widget = bauhaus::chooser (
        _ (field.label), options, int (last.method),
        [weak = weak_from_this ()] (int value)
          {
            auto self = weak.lock ();
            if (!self || !self->bound)
              return;
            auto &c = self->context;
            if (auto p = c.find<s> (self->id))
              {
                p->method = reconstruction (value);
                if (p->method == reconstruction::fdc && c.preferences)
                  p->fdc_iso = c.preferences->get (crossover);
                c.actions.send (c.editor.id (),
                                replace_settings{ self->id, *p });
              }
          },
        int (reset));
    gtk::attach<field_address> (widget, id, field.key);
    gtk_widget_set_tooltip_text (widget, _method_hint (kind));
    return widget;
  }

  void
  clear ()
  {
    if (auto *button = std::exchange (active, nullptr))
      gtk_toggle_button_set_active (button, false);
    claim.reset ();
  }

  void
  cancel_measurement ()
  {
    pending.reset ();
    if (auto end = std::exchange (cancel, {}))
      end ();
  }

  void
  stop ()
  {
    cancel_measurement ();
    clear ();
  }

  void
  show (GtkToggleButton *button, demosaic_mask which)
  {
    if (!gtk_toggle_button_get_active (button))
      {
        if (active == button)
          clear ();
        return;
      }
    clear ();
    active = button;
    mask = which;
    auto p = context.find<s> (id);
    if (!p || !p->supports (mask, kind) || !context.take_canvas)
      return clear ();
    claim = context.take_canvas (
        { .view =
              [this] (render_options &options)
            {
              if (auto now = context.find<s> (id);
                  now && active && now->supports (mask, kind))
                {
                  options.view = view_of<s> (id, demosaic_view{ mask });
                  options.show_mask = true;
                }
            },
          .ended = [this] { clear (); } });
    if (!claim || !claim->active ())
      clear ();
  }

  void
  toggle (GtkWidget *slider, demosaic_mask which, const char *text)
  {
    auto *button = toggle_button (
        text,
        [] (const paint_context &ctx)
          {
            _square (ctx);
            cairo_arc (ctx.cr, .5, .5, .35, -G_PI, G_PI);
            cairo_rectangle (ctx.cr, 0, 0, 1, 1);
            cairo_set_fill_rule (ctx.cr, CAIRO_FILL_RULE_EVEN_ODD);
            cairo_fill (ctx.cr);
          });
    _append (slider, button);
    links.push_back (gtk::connect (button, "toggled",
                                   [this, which] (GtkToggleButton *widget)
                                     { show (widget, which); }));
  }

  void
  measure ()
  {
    if (rendering || !pending || cancel)
      return;
    cancel = context.analyze (
        id, measurement_grid::native, capture_analysis,
        [this, weak = std::weak_ptr (pending)] (const typed_settings *result)
          {
            const auto requested = weak.lock ();
            if (!requested)
              return;
            pending.reset ();
            cancel = {};
            if (!result || *requested != context.editor.current ())
              return;
            if (auto p = context.find<s> (id))
              {
                const auto &found = result->as<s::measurement> ();
                p->radius = found.radius;
                p->sensitivity = found.sensitivity;
                context.actions.send (context.editor.id (),
                                      replace_settings{ id, *p });
              }
          });
  }

  void
  calculate (GtkWidget *slider)
  {
    auto *button = icon_button (
        _ ("calculate the capture sharpen radius from raw sensor data"),
        [] (const paint_context &ctx)
          {
            _square (ctx);
            cairo_set_line_width (ctx.cr, .07);
            cairo_arc (ctx.cr, .5, .5, .46, 0, 2 * G_PI);
            cairo_move_to (ctx.cr, .5, .32);
            cairo_line_to (ctx.cr, .5, .68);
            cairo_stroke (ctx.cr);
          });
    _append (slider, button);
    gtk_widget_set_sensitive (button, bool (context.analyze));
    links.push_back (
        gtk::connect (button, "clicked",
                      [this]
                        {
                          auto p = context.find<s> (id);
                          if (!p || !p->sharpen || !p->supports_capture (kind)
                              || pending || !context.analyze)
                            return;
                          pending = std::make_shared<const valid_edit> (
                              context.editor.current ());
                          measure ();
                        }));
  }

  void
  changed (const s &p)
  {
    if (pending && *pending != context.editor.current ())
      cancel_measurement ();
    if (active)
      {
        if (mask == demosaic_mask::dual)
          last.dual_threshold = p.dual_threshold;
        if (mask == demosaic_mask::contrast)
          last.sensitivity = p.sensitivity;
        if (!p.supports (mask, kind)
            || (mask != demosaic_mask::radius && last != p))
          clear ();
      }
    last = p;
  }
};

panel_content
_build (const panel_context &context, instance_id id, bool quick)
{
  auto state = std::make_shared<controls> (context, id);
  const auto defaults = module_defaults (context, s::name, id).as<s> ();
  auto *method = state->method (defaults.method);
  if (quick)
    return {
      method, [state] { state->bound = false; },
      [method] (const instance &item)
        { bauhaus::set_choice (method, int (item.params.as<s> ().method)); },
      method
    };
  typed_panel<s> panel (context, id);
  const auto choice = [&] (const char *key, auto member)
    {
      const auto &field = slider_spec (s::name, key);
      auto *w = panel.choose (_ (field.label), member, _choices (field),
                              int (defaults.*member));
      gtk::attach<field_address> (w, id, key);
      return w;
    };
  const auto slider = [&] (const char *key, auto member)
    {
      auto *w = panel.slider (key, member, defaults.*member);
      gtk::attach<field_address> (w, id, key);
      return w;
    };
  auto *dual = slider ("dual_threshold", &s::dual_threshold);
  auto *threshold = slider ("median", &s::median);
  auto *refine = choice ("refine", &s::refine);
  auto *smooth = choice ("smooth", &s::smooth);
  auto *greens = choice ("greens", &s::greens);
  auto *sharpen = gtk_check_button_new_with_label (_ ("enabled"));
  gtk::attach<field_address> (sharpen, id, "sharpen");
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_can_target (sharpen, false);
  gtk_widget_set_hexpand (sharpen, true);
  gtk_box_append (GTK_BOX (row), sharpen);
  _bind_switch (row, sharpen, context, id);
  state->links.push_back (gtk::connect (
      sharpen, "toggled",
      [context, id] (GtkCheckButton *button)
        {
          auto p = context.find<s> (id);
          const bool active = gtk_check_button_get_active (button);
          if (p && p->sharpen != active
              && p->supports_capture (context.editor.current ()->input.kind))
            {
              p->sharpen = active;
              context.actions.send (context.editor.id (),
                                    replace_settings{ id, *p });
            }
        }));
  auto *iterations = slider ("iterations", &s::iterations);
  auto *radius = slider ("radius", &s::radius);
  auto *sensitivity = slider ("sensitivity", &s::sensitivity);
  auto *boost = slider ("boost", &s::boost);
  auto *center = slider ("center", &s::center);
  gtk_widget_set_tooltip_text (
      dual, _ ("contrast threshold for dual demosaic.\nset to 0.0 for high "
               "frequency content\nset to 1.0 for flat content"));
  gtk_widget_set_tooltip_text (
      threshold, _ ("threshold for edge-aware median.\nset to 0.0 to switch "
                    "off\nset to 1.0 to ignore edges"));
  gtk_widget_set_tooltip_text (
      refine,
      _ ("LMMSE refinement steps. the median steps average the "
         "output,\nrefine adds some recalculation of red & blue channels"));
  gtk_widget_set_tooltip_text (
      smooth, _ ("how many color smoothing median steps after demosaicing"));
  gtk_widget_set_tooltip_text (
      greens,
      _ ("green channels matching method. only applies for some old sensors"));
  gtk_widget_set_tooltip_text (
      row,
      _ ("capture sharpen recovers details lost due to in-camera "
         "blurring\nwhich can be caused by diffraction, the anti-aliasing "
         "filter or other\nsources of gaussian-type blur"));
  gtk_widget_set_tooltip_text (iterations,
                               _ ("set effect strength by iterations"));
  gtk_widget_set_tooltip_text (
      radius, _ ("capture sharpen radius should reflect the overall gaussian "
                 "type blur\nof the camera sensor, possibly the anti-aliasing "
                 "filter and the lens.\nincreasing this too far will soon "
                 "lead to artifacts like halos and\nringing especially when "
                 "used with a large 'iterations' setting.\nset it to zero for "
                 "presets that should enforce auto calculation"));
  gtk_widget_set_tooltip_text (
      sensitivity,
      _ ("restrict capture sharpening to areas with high local "
         "contrast,\nincrease to exclude flat areas in very dark or noisy "
         "images,\ndecrease for well exposed and low noise images"));
  gtk_widget_set_tooltip_text (
      boost, _ ("further increase sharpen radius at image corners,\nthe sharp "
                "center of the image will not be affected"));
  gtk_widget_set_tooltip_text (center, _ ("adjust to the sharp image center"));
  state->toggle (dual, demosaic_mask::dual, _ ("toggle mask visualization"));
  state->calculate (radius);
  state->toggle (sensitivity, demosaic_mask::contrast,
                 _ ("visualize sharpened areas"));
  state->toggle (boost, demosaic_mask::radius,
                 _ ("visualize the overall radius"));

  auto content = panel.content (
      [=] (const s &p)
        {
          state->changed (p);
          bauhaus::set_choice (method, int (p.method));
          const bool capture = p.supports_capture (state->kind);
          const bool color = capture && !p.passthrough ();
          gtk_widget_set_visible (dual, p.dual ());
          gtk_widget_set_visible (threshold, p.method == reconstruction::ppg);
          gtk_widget_set_visible (refine, p.method == reconstruction::lmmse);
          gtk_widget_set_visible (smooth, color && !p.dual ());
          gtk_widget_set_visible (greens,
                                  color && state->kind == input_kind::bayer);
          gtk_check_button_set_active (GTK_CHECK_BUTTON (sharpen), p.sharpen);
          gtk_widget_set_sensitive (row, capture);
          gtk_widget_set_sensitive (sharpen, capture);
          for (auto *widget : { iterations, radius, sensitivity, boost })
            gtk_widget_set_sensitive (widget, capture && p.sharpen);
          gtk_widget_set_sensitive (center,
                                    capture && p.sharpen && p.boost > 0);
        });
  auto *box = GTK_BOX (content.widget);
  gtk_box_set_spacing (box, 0);
  gtk_widget_set_margin_start (content.widget, 4);
  gtk_widget_set_margin_end (content.widget, 4);
  gtk_box_prepend (box, method);
  auto *title = gtk_label_new (_ ("capture sharpen controls"));
  gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
  gtk_widget_set_margin_top (title, 4);
  gtk_box_insert_child_after (box, title, greens);
  auto *line = gtk_separator_new (GTK_ORIENTATION_HORIZONTAL);
  gtk_box_insert_child_after (box, line, title);
  gtk_box_insert_child_after (box, row, line);
  content.primary = method;
  content.unbind = [state, row, sharpen, unbind = std::move (content.unbind)]
    {
      unbind_input (row);
      unbind_input (sharpen);
      state->bound = false;
      state->links.clear ();
      state->stop ();
      unbind ();
    };
  content.reset = [state] { state->stop (); };
  content.focus = [state] (bool on)
    {
      if (!on)
        state->stop ();
    };
  content.preview = [state] (const view_frame *frame)
    {
      state->rendering = !frame;
      state->measure ();
    };
  return content;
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
