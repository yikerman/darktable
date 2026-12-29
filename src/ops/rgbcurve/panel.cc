/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "dt_hl_rgbcurve_sample_cpu.h"
#include "runtime/analysis.h"
#include "runtime/point.h"
#include "session/chart/calibration.h"
#include "settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <HalideBuffer.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
rgbcurve_actions ()
{
  static constexpr std::array tabs{
    tab_element ("channel/red", N_ ("red")),
    tab_element ("channel/green", N_ ("green")),
    tab_element ("channel/blue", N_ ("blue"))
  };
  return tabs;
}

namespace
{
using s = rgbcurve_settings;

struct sample
{
  double low, mean, high, output = 0;

  void
  draw (const paint_context &ctx, bool local = true) const
  {
    auto *cr = ctx.cr;
    cairo_set_source_rgba (cr, local ? .7 : .5, local ? .5 : .7, .5,
                           local ? .33 : .15);
    cairo_rectangle (cr, ctx.width * low, 0, ctx.width * (high - low),
                     ctx.height);
    cairo_fill (cr);
    cairo_set_source_rgba (cr, local ? .9 : .5, .7, local ? .7 : .5, .5);
    cairo_move_to (cr, ctx.width * mean, 0);
    cairo_line_to (cr, ctx.width * mean, ctx.height);
    cairo_stroke (cr);
    if (!local)
      return;
    cairo_set_source_rgb (cr, .1, .1, .1);
    cairo_set_font_size (cr, .052 * ctx.width);
    cairo_move_to (cr, .02 * ctx.width, .06 * ctx.height);
    cairo_show_text (cr, std::format ("{:.2f} / {:.2f} ({:+.2f})", 100 * mean,
                                      100 * output, 100 * (output - mean))
                             .c_str ());
  }
};

struct panel : std::enable_shared_from_this<panel>
{
  panel_context context;
  instance_id id;
  GtkWidget *mode, *tabs, *area, *interpolator, *chart_interpolator, *preserve,
      *load, *show, *create;
  std::array<GtkToggleButton *, 3> buttons;
  GtkCheckButton *gray;
  GtkLabel *status;
  std::size_t channel = 0, epoch = 0;
  bool bound = true, updating = false;
  std::optional<gesture> drag{};
  std::optional<sample> reading{};
  std::vector<picker_values> live{};
  std::optional<scope_counts> histogram{};
  gtk::connections links{};
  std::optional<job<s>> loading{};
  gtk::wakeup ready{ [this]
                       {
                         if (auto done = take_finished (loading))
                           {
                             try
                               {
                                 replace (done->get ());
                               }
                             catch (const std::exception &e)
                               {
                                 gtk_label_set_text (status, e.what ());
                               }
                           }
                       } };

  panel (const panel_context &c, instance_id id) : context (c), id (id) {}

  void
  clear ()
  {
    ++epoch;
    reading.reset ();
    if (loading)
      {
        loading->cancel ();
        loading.reset ();
      }
  }

  void
  replace (s p)
  {
    if (!bound || !context.find (id))
      return;
    clear ();
    context.actions.send (context.editor.id (),
                          replace_settings{ id, std::move (p), drag });
  }

  void
  change (auto apply)
  {
    if (!bound || updating)
      return;
    if (auto p = context.find<s> (id))
      {
        apply (*p);
        if (p->channels[0].method == interpolation::linear
            && !p->supports_chart ())
          p->channels[0].method = interpolation::monotone_hermite;
        replace (std::move (*p));
      }
  }

  void
  edit (drag_phase phase, const curve_points &points)
  {
    if (phase == drag_phase::begin)
      {
        if (context.find (id))
          drag = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (drag)
          change ([&] (s &p) { p.channels[channel].points = points; });
      }
    else if (const auto token = std::exchange (drag, {}))
      context.actions.send (token->session,
                            end_drag{ *token, phase == drag_phase::cancel });
  }

  void
  refresh (const s &p)
  {
    updating = true;
    const bool linked = p.mode == rgbcurve_mode::linked;
    if (linked)
      channel = 0;
    const auto &curve = p.channels[channel];
    const bool chart = curve.method == interpolation::linear;
    gtk_widget_set_visible (tabs, !linked);
    gtk_widget_set_visible (preserve, linked);
    gtk_widget_set_visible (interpolator, !chart);
    gtk_widget_set_visible (chart_interpolator, chart);
    gtk_toggle_button_set_active (buttons[channel], true);
    bauhaus::set_choice (mode, int (p.mode));
    bauhaus::set_choice (chart ? chart_interpolator : interpolator,
                         int (curve.method));
    bauhaus::set_choice (preserve, p.preserve_colors);
    gtk_check_button_set_active (gray, p.compensate_middle_grey);
    set_curve (area, curve.points,
               { .method = curve.method,
                 .background = [this, linked] (const paint_context &ctx)
                   {
                     if (histogram)
                       draw_input_histogram (
                           ctx, *histogram, context.linear_histogram (),
                           linked ? std::nullopt
                                  : std::optional (int (channel)));
                     if (const auto current = context.find<s> (id))
                       for (const auto &v : live)
                         position (*current, v).draw (ctx, false);
                     if (reading)
                       reading->draw (ctx);
                   } });
    updating = false;
  }

  sample
  position (const s &p, const picker_values &v,
            const picker_values *output = nullptr) const
  {
    const auto &m
        = working_profile (context.editor.current ()->working).to_xyz;
    const auto convert = [&] (const auto &rgb)
      {
        float value;
        Halide::Runtime::Buffer<float, 1> result (&value, 1);
        const int component
            = p.mode == rgbcurve_mode::linked ? 3 : int (channel);
        if (dt_hl_rgbcurve_sample_cpu (rgb[0], rgb[1], rgb[2], m[1], m[4],
                                       m[7], component,
                                       p.compensate_middle_grey, result))
          throw std::runtime_error (_ ("could not measure the curve sample"));
        return value;
      };
    return { convert (v.minimum), convert (v.mean), convert (v.maximum),
             output ? convert (output->mean) : 0 };
  }

  void
  receive (const picked_colors &result, bool make)
  {
    const auto p = context.find<s> (id);
    if (!p)
      return;
    const auto &v = result.input;
    const auto mods = result.modifiers;
    const double increment = mods == GDK_CONTROL_MASK ? .05
                             : mods == GDK_SHIFT_MASK ? -.05
                                                      : 0.;
    const auto value
        = position (*p, v, make ? nullptr : &result.output.value ());
    if (make)
      change (
          [&] (s &next)
            {
              next.channels[channel] = picked_curve (value.low, value.mean,
                                                     value.high, increment);
            });
    else
      {
        reading = { std::clamp (value.low, 0., 1.),
                    std::clamp (value.mean, 0., 1.),
                    std::clamp (value.high, 0., 1.), value.output };
        refresh (*p);
      }
  }

  void
  request (bool make, bool area_pick)
  {
    if (!context.find (id))
      return;
    context.pick_area (
        { make ? create : show, id, measurement_space::working, false,
          area_pick ? sample_extent::area : sample_extent::point, true },
        [this, make]
          {
            clear ();
            return [weak = weak_from_this (), ticket = epoch,
                    snapshot = context.editor.current (),
                    make] (const picked_colors &sample)
              {
                auto self = weak.lock ();
                if (self && self->bound && self->epoch == ticket
                    && snapshot == self->context.editor.current ())
                  {
                    ++self->epoch;
                    self->receive (sample, make);
                  }
              };
          });
  }

  void
  open ()
  {
    clear ();
    gtk_label_set_text (status, "");
    choose_files (
        load, file_choice::open, _ ("load chart calibration"),
        [weak = weak_from_this (), ticket = epoch] (file_reply reply)
          {
            auto self = weak.lock ();
            if (!self || !self->bound || ticket != self->epoch
                || !self->context.find (self->id))
              return;
            gtk_label_set_text (self->status, reply.error.c_str ());
            if (reply.paths.empty ())
              return;
            self->loading = self->context.workers->submit (
                [path = reply.paths.front ()] (std::stop_token)
                  {
                    std::ifstream stream (path);
                    const auto calibration = chart::read_csv (stream);
                    if (calibration.tone.empty ())
                      throw std::invalid_argument (
                          _ ("this calibration contains no tone curve"));
                    return chart_rgbcurve (calibration.tone);
                  },
                self->ready.remote ());
            if (!self->loading)
              gtk_label_set_text (self->status,
                                  _ ("could not load chart calibration"));
          });
  }

  GtkWidget *
  choose (const char *key, auto apply, bool omit_chart = false)
  {
    const auto &field = slider_spec (s::name, key);
    std::vector<bauhaus::option> options;
    for (const auto *name : field.choices)
      options.push_back ({ int (options.size ()), _ (name) });
    if (omit_chart)
      options.pop_back ();
    auto *control = bauhaus::chooser (
        _ (field.label), options, std::get<std::int32_t> (field.initial),
        [weak = weak_from_this (), apply] (int value)
          {
            if (auto self = weak.lock ())
              self->change ([&] (s &p) { apply (p, value); });
          });
    gtk::attach<field_address> (control, id, key);
    if (field.tooltip)
      gtk_widget_set_tooltip_text (control, _ (field.tooltip));
    return control;
  }

  GtkWidget *
  build ()
  {
    auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
    mode = choose ("curve_autoscale", [] (s &p, int value)
                     { p.set_mode (rgbcurve_mode (value)); });
    gtk_box_append (box, mode);
    auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
    gtk_box_append (box, GTK_WIDGET (row));
    tabs = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class (tabs, "linked");
    gtk_box_append (row, tabs);
    const std::array labels{ _ ("R"), _ ("G"), _ ("B") };
    const std::array tips{ _ ("curve nodes for r channel"),
                           _ ("curve nodes for g channel"),
                           _ ("curve nodes for b channel") };
    for (std::size_t i = 0; i < buttons.size (); ++i)
      {
        auto *button = gtk_toggle_button_new_with_label (labels[i]);
        gtk_widget_set_tooltip_text (button, tips[i]);
        gtk_box_append (GTK_BOX (tabs), button);
        buttons[i] = GTK_TOGGLE_BUTTON (button);
        if (i)
          gtk_toggle_button_set_group (buttons[i], buttons[0]);
        links.push_back (gtk::connect (
            button, "toggled",
            [this, i]
              {
                if (updating || !gtk_widget_get_visible (tabs)
                    || !gtk_toggle_button_get_active (buttons[i]))
                  return;
                if (const auto p = context.find<s> (id))
                  {
                    clear ();
                    channel = i;
                    refresh (*p);
                  }
              }));
      }
    auto *space = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand (space, true);
    gtk_box_append (row, space);
    show = bauhaus::picker_button (_ ("show color"));
    create = bauhaus::picker_button (_ ("create curve"));
    gtk_widget_set_tooltip_text (show,
                                 _ ("pick GUI color from image\nctrl+click or "
                                    "right-click to select an area"));
    gtk_widget_set_tooltip_text (
        create, _ ("create a curve based on an area from the image\ndrag to "
                   "create a flat curve\nctrl+drag to create a positive "
                   "curve\nshift+drag to create a negative curve"));
    gtk_widget_set_sensitive (show, bool (context.pick_area));
    gtk_widget_set_sensitive (create, bool (context.pick_area));
    for (auto *button : { show, create })
      {
        const bool make = button == create;
        gtk_box_append (row, button);
        auto &modifiers = gtk::attach<GdkModifierType> (button);
        links.push_back (gtk::connect (
            button, "clicked",
            [this, make, &modifiers]
              {
                const auto mods = std::exchange (modifiers, {});
                request (make, make || mods == GDK_CONTROL_MASK);
              }));
        bind_input (button, { .secondary
                              = [this, make] (auto) { request (make, true); },
                              .capture = true,
                              .press =
                                  [&modifiers] (auto p)
                                {
                                  modifiers = p.modifiers;
                                  return false;
                                } });
      }
    area = curve_editor (
        _ ("rgb curve"), { { 0, 0 }, { 1, 1 } },
        { .changed
          = [this] (drag_phase phase, std::size_t, const curve_points &points)
            { edit (phase, points); },
          .reset
          = [this] { change ([&] (s &p) { p.channels[channel] = {}; }); },
          .size = context.graph (id) },
        curve_view{});
    gtk_box_append (box, area);
    const auto interpolate = [] (s &p, int value)
      {
        for (auto &curve : p.channels)
          curve.method = interpolation (value);
      };
    interpolator = choose ("red_interpolator", interpolate, true);
    chart_interpolator = choose ("red_interpolator", interpolate);
    for (auto *control : { interpolator, chart_interpolator })
      {
        gtk_widget_set_tooltip_text (control,
                                     _ ("change this method if you see "
                                        "oscillations or cusps in the curve"));
        gtk_box_append (box, control);
      }
    gray = GTK_CHECK_BUTTON (
        gtk_check_button_new_with_label (_ ("compensate middle gray")));
    gtk_box_append (box, GTK_WIDGET (gray));
    gtk::attach<field_address> (gray, id, "compensate_middle_grey");
    links.push_back (gtk::connect (
        gray, "toggled",
        [this]
          {
            change ([&] (s &p)
                      { p.compensate (gtk_check_button_get_active (gray)); });
          }));
    preserve = choose ("preserve_colors",
                       [] (s &p, int value) { p.preserve_colors = value; });
    gtk_box_append (box, preserve);
    load = gtk_button_new_with_label (_ ("load chart calibration"));
    gtk_widget_set_sensitive (load, context.workers != nullptr);
    links.push_back (gtk::connect (load, "clicked", [this] { open (); }));
    gtk_box_append (box, load);
    status = GTK_LABEL (gtk_label_new (nullptr));
    gtk_label_set_wrap (status, true);
    gtk_box_append (box, GTK_WIDGET (status));
    refresh (present (context.find<s> (id)));
    return GTK_WIDGET (box);
  }

  void
  unbind ()
  {
    bound = false;
    clear ();
    links.clear ();
    unbind_curve (area);
    unbind_input (show);
    unbind_input (create);
    cancel_dialog (load);
  }
};
}

panel_content
rgbcurve_panel (const panel_context &context, instance_id id)
{
  auto state = std::make_shared<panel> (context, id);
  panel_content result{ state->build (),
                        [state] { state->unbind (); },
                        [state] (const instance &item)
                          {
                            if (state->bound)
                              {
                                state->clear ();
                                state->refresh (item.params.as<s> ());
                              }
                          },
                        state->mode,
                        {},
                        [state] (const scope_counts *value)
                          {
                            state->histogram = value ? std::optional (*value)
                                                     : std::nullopt;
                            gtk_widget_queue_draw (state->area);
                          },
                        {},
                        {},
                        [state] (std::span<const picker_values> working,
                                 std::span<const picker_values>)
                          {
                            state->live.assign (working.begin (),
                                                working.end ());
                            gtk_widget_queue_draw (state->area);
                          } };
  bind_channels (result, context, id, state->buttons, rgbcurve_actions ());
  return result;
}
}
