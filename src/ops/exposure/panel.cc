/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "dt_hl_exposure_spot_cpu.h"
#include "ir/prepare.h"
#include "runtime/analysis.h"
#include "runtime/point.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <HalideBuffer.h>
#include <algorithm>
#include <format>
#include <glib/gi18n.h>

namespace dt::ops
{
settings
exposure_defaults (const panel_context &c, instance_id id)
{
  const auto image = c.editor.current ();
  const auto first
      = std::ranges::find_if (image->stack, [] (const instance &i)
                                { return i.params.is<exposure_settings> (); });
  return default_exposure (first != image->stack.end () && first->id == id,
                           image->input.kind != input_kind::rgb
                               && c.workflow < pixel_workflow::display,
                           image->input.kind == input_kind::monochrome,
                           c.baseline);
}

namespace
{
const setting<double> _lightness{
  "darkroom/modules/exposure", "lightness", N_ ("lightness"), 50, 0, 100
};
const setting<bool> _expanded{ "plugins/darkroom/exposure", "mapping",
                               N_ ("area exposure mapping"), false };

struct spot
{
  float input, measured, gray, target_gray;
  std::optional<float> correction;
};

spot
_sample (const std::array<float, 3> &rgb,
         dt_colorspaces_color_profile_type_t working, float adjustment,
         float target)
{
  const auto &m = working_profile (working).to_xyz;
  Halide::Runtime::Buffer<float, 1> result (6);
  if (dt_hl_exposure_spot_cpu (rgb[0], rgb[1], rgb[2], m[1], m[4], m[7],
                               adjustment, target, result))
    throw std::runtime_error (_ ("could not measure exposure"));
  return { result (0), result (1), result (2), result (3),
           result (5) ? std::optional (result (4)) : std::nullopt };
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context c;
  instance_id id;
  exposure_settings defaults;
  GtkWidget *ev, *black = nullptr, *percentile = nullptr, *target = nullptr;
  GtkWidget *mode = nullptr, *bias = nullptr, *highlight = nullptr;
  GtkWidget *manual = nullptr, *automatic = nullptr, *correction = nullptr;
  GtkWidget *area_mode = nullptr, *target_l = nullptr, *input_l = nullptr;
  GtkWidget *origin = nullptr, *goal = nullptr;
  gtk::connections links{};
  bool bound = true, measure = false;
  float lightness, gray = 0, target_gray = 0;
  std::optional<gesture> active{};
  std::optional<std::array<float, 3>> sample{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  sensor_readout selected{};
  std::optional<raw_histogram> histogram{};
  std::optional<job<raw_histogram>> reading{};
  gtk::wakeup ready{ [this]
                       {
                         if (auto done = take_finished (reading))
                           {
                             histogram = done->get ();
                             if (const auto p = c.find<exposure_settings> (id))
                               show (*p);
                           }
                       } };

  controls (const panel_context &c, instance_id id)
      : c (c), id (id),
        defaults (exposure_defaults (c, id).as<exposure_settings> ()),
        ev (slider (exposure_field::ev, _ ("adjust the exposure correction"))),
        lightness (c.preferences ? c.preferences->get (_lightness)
                                 : _lightness.initial)
  {
  }

  GtkWidget *
  slider (exposure_field field, const char *tip)
  {
    auto *w = exposure_control ({ id, field }, c.editor, c.actions, c.events,
                                defaults);
    gtk_widget_set_tooltip_text (w, tip);
    return w;
  }

  void
  set (exposure_field field, float v)
  {
    const auto p = bound ? c.find<exposure_settings> (id) : std::nullopt;
    if (p && exposure_value (*p, field) != v)
      c.actions.send (c.editor.id (), set_exposure{ id, field, v, active });
  }

  void
  show (const exposure_settings &p)
  {
    if (!p.deflicker || !c.original)
      return;
    const auto current = read_sensor (c.editor.current (), c.original->facts);
    if (selected != current)
      {
        selected = current;
        histogram.reset ();
        gtk_label_set_text (GTK_LABEL (correction), "");
        if (reading)
          reading->cancel ();
        reading.reset ();
      }
    if (histogram)
      {
        const float ev = deflicker_ev (*histogram, p.percentile, p.target);
        gtk_label_set_text (GTK_LABEL (correction),
                            std::format ("{:.2f} {}", ev, _ ("EV")).c_str ());
      }
    else if (!reading && c.workers)
      reading = c.workers->submit (
          [source = c.original, current] (std::stop_token)
            { return analyze_raw (*source, current); }, ready.remote ());
  }

  void
  refresh (const exposure_settings &p)
  {
    pending.reset ();
    if (!active && !updating)
      {
        sample.reset ();
        if (input_l)
          {
            gray = 0;
            gtk_widget_queue_draw (origin);
            gtk_label_set_text (GTK_LABEL (input_l), _ ("L : N/A"));
          }
      }
    if (!mode)
      return;
    bauhaus::set_choice (mode, p.deflicker);
    gtk_widget_set_visible (manual, !p.deflicker);
    gtk_widget_set_visible (automatic, p.deflicker);
    gtk_check_button_set_active (GTK_CHECK_BUTTON (bias), p.compensate_bias);
    gtk_check_button_set_active (GTK_CHECK_BUTTON (highlight),
                                 p.compensate_highlights);
    show (p);
  }

  void
  unbind ()
  {
    bound = false;
    pending.reset ();
    links.clear ();
    if (reading)
      reading->cancel ();
    reading.reset ();
    for (auto *w : { ev, black, percentile, target })
      if (w)
        unbind_exposure (w);
    if (target_l)
      bauhaus::set_change (target_l, {});
    if (const auto end = std::exchange (active, {}))
      c.actions.send (c.editor.id (), end_drag{ *end, true });
  }

  bool updating = false;
  void
  display (float value)
  {
    lightness = value;
    target_gray = _sample ({}, DT_COLORSPACE_LIN_REC709, 0, value).target_gray;
    if (target_l)
      {
        bauhaus::set_value (target_l, value);
        gtk_widget_queue_draw (goal);
      }
    if (c.preferences)
      c.preferences->set (_lightness, double (value));
  }

  void
  apply ()
  {
    if (!sample)
      return;
    const auto p = c.find<exposure_settings> (id);
    if (!p || p->deflicker)
      return;
    const auto compensation = exposure_compensation (*p, c.facts);
    const auto result = _sample (*sample, c.editor.current ()->working,
                                 p->ev + compensation, lightness);
    if (input_l)
      {
        gtk_label_set_text (
            GTK_LABEL (input_l),
            std::format ("{} {:.1f} %", _ ("L :"), result.input).c_str ());
        gray = result.gray;
        gtk_widget_queue_draw (origin);
      }
    if (measure)
      display (result.measured);
    else if (result.correction)
      {
        updating = true;
        set (exposure_field::ev, *result.correction - compensation);
        updating = false;
      }
  }

  void
  pick ()
  {
    if (!c.find (id))
      return;
    pending
        = std::make_shared<const edit_session::snapshot> (c.editor.current ());
    c.pick_area (
        id, measurement_space::working,
        [weak = std::weak_ptr (pending), this] (const picker_values &values)
          {
            const auto requested = weak.lock ();
            if (!requested || *requested != c.editor.current ())
              return;
            pending.reset ();
            sample = values.mean;
            apply ();
          });
  }

  void
  drag (drag_phase phase, double value)
  {
    if (!bound || !c.find (id))
      return;
    const auto session = c.editor.id ();
    if (phase == drag_phase::begin && sample && !measure)
      active = c.actions.begin (session, id, exposure_field::ev);
    if (phase == drag_phase::update || phase == drag_phase::cancel)
      {
        display (float (value));
        if (!measure && active && phase == drag_phase::update)
          apply ();
      }
    if (phase == drag_phase::end || phase == drag_phase::cancel)
      if (const auto end = std::exchange (active, {}))
        c.actions.send (session,
                        end_drag{ *end, phase == drag_phase::cancel });
  }

  GtkWidget *
  swatch (const char *label, bool input)
  {
    return drawing_area (
        label, 48, 20,
        [weak = weak_from_this (), input] (const paint_context &ctx)
          {
            if (auto self = weak.lock ())
              {
                const auto v = input ? self->gray : self->target_gray;
                cairo_set_source_rgb (ctx.cr, v, v, v);
                cairo_rectangle (ctx.cr, 4, 3, ctx.width - 8, ctx.height - 6);
                cairo_fill (ctx.cr);
              }
          });
  }

  GtkWidget *
  mapping ()
  {
    auto *expander = gtk_expander_new (_ ("area exposure mapping"));
    gtk_widget_set_tooltip_text (expander,
                                 _ ("match a selected area to the same target "
                                    "brightness across images"));
    auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_expander_set_child (GTK_EXPANDER (expander), box);
    if (c.preferences)
      {
        gtk_expander_set_expanded (GTK_EXPANDER (expander),
                                   c.preferences->get (_expanded));
        links.push_back (
            gtk::connect (expander, "notify::expanded",
                          [this, expander]
                            {
                              c.preferences->set (
                                  _expanded, bool (gtk_expander_get_expanded (
                                                 GTK_EXPANDER (expander))));
                            }));
      }
    area_mode = bauhaus::chooser (
        _ ("area mode"), { { 0, _ ("correction") }, { 1, _ ("measure") } }, 0,
        [weak = weak_from_this ()] (int v)
          {
            if (auto self = weak.lock (); self && self->bound)
              {
                self->measure = v;
                if (!v)
                  self->apply ();
              }
          });
    gtk_widget_set_tooltip_text (
        area_mode,
        _ ("correction maps the selected area to the target\nmeasure sets the "
           "target from the current exposure"));
    gtk_box_append (GTK_BOX (box), area_mode);
    auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append (GTK_BOX (box), row);
    auto *from = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    auto *to = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append (GTK_BOX (row), from);
    gtk_box_append (GTK_BOX (row), to);
    gtk_widget_set_hexpand (to, true);
    gtk_box_append (GTK_BOX (from), gtk_label_new (_ ("input")));
    gtk_box_append (GTK_BOX (to), gtk_label_new (_ ("target")));
    origin = swatch (_ ("the input color that should be mapped to the target"),
                     true);
    goal = swatch (_ ("the desired target exposure after mapping"), false);
    gtk_box_append (GTK_BOX (from), origin);
    gtk_box_append (GTK_BOX (to), goal);
    input_l = gtk_label_new (_ ("L : N/A"));
    gtk_box_append (GTK_BOX (from), input_l);
    std::vector<bauhaus::stop> gradient;
    for (int i = 0; i <= 10; ++i)
      {
        const float x
            = _sample ({}, DT_COLORSPACE_LIN_REC709, 0, i * 10).target_gray;
        gradient.push_back ({ i * .1, { x, x, x, 1 } });
      }
    target_l = bauhaus::slider (
        _ ("lightness"), { 0, 100, 0, 50, 1, 0, 100, "%" }, lightness,
        [this] (drag_phase phase, double value) { drag (phase, value); },
        std::move (gradient));
    gtk_box_append (GTK_BOX (to), target_l);
    display (lightness);
    return expander;
  }

  GtkWidget *
  toggle (exposure_field field, const char *key, const std::string &label,
          const char *tip)
  {
    auto *w = gtk_check_button_new ();
    auto *text = gtk_label_new (label.c_str ());
    gtk_label_set_ellipsize (GTK_LABEL (text), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign (GTK_LABEL (text), 0);
    gtk_check_button_set_child (GTK_CHECK_BUTTON (w), text);
    gtk_widget_set_tooltip_text (w, tip);
    gtk::attach<field_address> (w, id, key);
    links.push_back (
        gtk::connect (w, "toggled", [this, field] (GtkCheckButton *b)
                        { set (field, gtk_check_button_get_active (b)); }));
    bind_input (
        w,
        { .double_click =
              [weak = weak_from_this (), field, key] (pointer_sample point)
            {
              if (auto self = weak.lock ();
                  self && self->bound
                  && !(point.modifiers == GDK_CONTROL_MASK && self->c.automatic
                       && self->c.automatic (self->id, key)))
                self->set (field, exposure_value (self->defaults, field));
            },
          .capture = true });
    return w;
  }

  GtkWidget *
  build ()
  {
    auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    mode = bauhaus::chooser (
        _ ("mode"), { { 0, _ ("manual") }, { 1, _ ("automatic") } }, 0,
        [weak = weak_from_this ()] (int v)
          {
            if (auto self = weak.lock ())
              self->set (exposure_field::deflicker, v);
          });
    gtk::attach<field_address> (mode, id, "deflicker");
    gtk_widget_set_sensitive (mode,
                              c.original && c.original->integer_mosaic ());
    gtk_box_append (GTK_BOX (box), mode);
    manual = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    automatic = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append (GTK_BOX (box), manual);
    gtk_box_append (GTK_BOX (box), automatic);
    bias = toggle (exposure_field::compensate_bias, "compensate_bias",
                   std::format ("{} ({:+.1f} {})",
                                _ ("compensate camera exposure"),
                                c.facts.camera_bias, _ ("EV")),
                   _ ("automatically remove the camera exposure bias\nthis is "
                      "useful if you exposed the image to the right"));
    highlight = toggle (
        exposure_field::compensate_highlights, "compensate_highlights",
        std::format ("{} ({:.1f} {})", _ ("highlight preservation mode"),
                     c.facts.highlight_bias, _ ("EV")),
        _ ("remove the camera's hidden exposure bias in HDR, highlight "
           "preservation, dynamic range or HLG tone mode"));
    gtk_widget_set_visible (highlight, c.facts.highlight_bias > 0);
    for (auto *w : { bias, highlight, ev })
      gtk_box_append (GTK_BOX (manual), w);
    percentile = slider (exposure_field::percentile,
                         _ ("where in the histogram to meter for deflicking. "
                            "50% is the median"));
    target = slider (exposure_field::target,
                     _ ("where to place the exposure level for processed "
                        "pictures, in EV below overexposure"));
    auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append (GTK_BOX (row), gtk_label_new (_ ("computed EC:")));
    correction = gtk_label_new ("");
    gtk_widget_set_tooltip_text (
        correction, _ ("what exposure correction has actually been used"));
    gtk_box_append (GTK_BOX (row), correction);
    for (auto *w : { percentile, target, row })
      gtk_box_append (GTK_BOX (automatic), w);
    black = slider (
        exposure_field::black,
        _ ("adjust the black level to unclip negative RGB values\nraising it "
           "can push near-black colors out of gamut"));
    gtk_box_append (GTK_BOX (box), black);
    gtk_box_append (GTK_BOX (box), mapping ());
    return box;
  }
};

panel_content
_panel (const panel_context &c, instance_id id, bool quick)
{
  auto state = std::make_shared<controls> (c, id);
  auto *box = quick ? state->ev : state->build ();
  auto *button = bauhaus::add_picker (
      state->ev, _ ("set the exposure adjustment using the selected area"));
  gtk_widget_set_sensitive (button, bool (c.pick_area));
  if (c.pick_area)
    state->links.push_back (gtk::connect (
        button, "clicked", [self = state.get ()] { self->pick (); }));
  state->refresh (present (c.find<exposure_settings> (id)));
  return { box, [state] { state->unbind (); }, [state] (const instance &item)
             { state->refresh (item.params.as<exposure_settings> ()); },
           state->ev };
}
}

panel_content
exposure_panel (const panel_context &c, instance_id id)
{
  return _panel (c, id, false);
}

panel_content
exposure_quick (const panel_context &c, instance_id id)
{
  return _panel (c, id, true);
}
}
