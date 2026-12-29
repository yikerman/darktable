/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "panel.hpp"
#include "dt_hl_colorzones_graph_cpu.h"
#include "runtime/device.h"
#include "runtime/point.h"
#include "tool.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <HalideBuffer.h>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
colorzones_actions ()
{
  static constexpr std::array tabs{
    tab_element ("channel/lightness", N_ ("lightness")),
    tab_element ("channel/chroma", N_ ("chroma")),
    tab_element ("channel/hue", N_ ("hue"))
  };
  return tabs;
}

namespace
{
using settings = colorzones_settings;
constexpr auto group = "plugins/darkroom/colorzones";
const setting<int> graph_height{
  group, "graphheight", N_ ("color zones graph height"), 200, 100, 300
};
const setting<int> active_tab{ group, "gui_channel", N_ ("channel"), 0, 0, 2 };
const setting<double> bg_sat{
  group,
  "bg_sat_factor",
  N_ ("saturation factor of the color zones background"),
  .5,
  .1,
  1
};

struct viewport
{
  double zoom = 1;
  knot origin{};

  void
  focus (knot fixed, knot pointer)
  {
    origin = { std::clamp (fixed.x - pointer.x / zoom, 0., 1 - 1 / zoom),
               std::clamp (fixed.y - pointer.y / zoom, 0., 1 - 1 / zoom) };
  }

  knot
  position (knot p) const
  {
    return { origin.x + p.x / zoom, origin.y + p.y / zoom };
  }
};

struct graph
{
  double w, h;
  viewport view;

  graph (int width, int height, viewport view)
      : w (std::max (1, width - 10)), h (std::max (1, height - 10)),
        view (view)
  {
  }
  knot
  pointer (pointer_sample p) const
  {
    return { std::clamp ((p.x - 5) / w, 0., 1.),
             std::clamp (1 - (p.y - 5) / h, 0., 1.) };
  }
  double
  x (double u) const
  {
    return w * (u - view.origin.x) * view.zoom;
  }
  double
  y (double v) const
  {
    return h * (1 - (v - view.origin.y) * view.zoom);
  }

  void
  plot (cairo_t *cr, const settings &p, int axis, bool reverse = false) const
  {
    std::array<float, 256> curve;
    p.sample (axis, curve);
    for (int j = 0; j < 256; ++j)
      {
        const int i = reverse ? 255 - j : j;
        cairo_line_to (cr, x (i / 255.), y (curve[i]));
      }
  }

  void
  marker (cairo_t *cr, zone_range range, bool live) const
  {
    cairo_set_source_rgba (cr, live ? .5 : 1, live ? .7 : 1, live ? .5 : 1,
                           live ? .15 : .25);
    cairo_rectangle (cr, x (range.low), 0,
                     std::max (0., x (range.high) - x (range.low)), h);
    cairo_fill (cr);
    if (live)
      cairo_set_source_rgba (cr, .5, .7, .5, .5);
    else
      cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_set_line_width (cr, live ? 1 : 2);
    cairo_move_to (cr, x (range.center), 0);
    cairo_line_to (cr, x (range.center), h);
    cairo_stroke (cr);
  }

  void
  histogram (cairo_t *cr, const scope_counts &counts, int channel) const
  {
    std::uint32_t peak = 0;
    for (int i = channel == 2 ? 0 : 1; i < scope_counts::bins; ++i)
      peak = std::max (peak, counts.at (channel, i));
    if (!peak)
      return;
    const auto max = std::log1p (peak);
    cairo_set_source_rgba (cr, .2, .2, .2, .5);
    cairo_move_to (cr, x (0), h);
    for (int i = 0; i < scope_counts::bins; ++i)
      cairo_line_to (cr, x (i / 255.),
                     y (std::log1p (counts.at (channel, i)) / max));
    cairo_line_to (cr, x (1), h);
    cairo_fill (cr);
  }
};

double
_speed (GdkModifierType modifiers)
{
  return modifiers & GDK_SHIFT_MASK     ? 10.
         : modifiers & GDK_CONTROL_MASK ? .1
                                        : 1.;
}

picker_values
_lch (const picker_values &sample, dt_colorspaces_color_profile_type_t working)
{
  const auto convert = [&] (const auto &rgb)
    {
      auto pixel = image_buffer::allocate (
          { 0, 0, 1, 1 }, { color_model::rgb, channel_role::padding });
      for (int c = 0; c < 3; ++c)
        pixel (0, 0, c) = rgb[c];
      pixel (0, 0, 3) = 1;
      const auto value = on_host (
          [&] (device_chain &chain)
            {
              return measure (chain, rgb_to_lab (chain, pixel, working),
                              { measurement_kind::picker,
                                measurement_space::lch, pixel.bounds () });
            });
      return std::get<picker_values> (value.values).mean;
    };
  return { convert (sample.mean), convert (sample.minimum),
           convert (sample.maximum) };
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  colorzones_services services;
  GtkWidget *area{}, *strip{}, *method{}, *picker{}, *create{};
  GtkNotebook *tabs{};
  GtkCheckButton *brush{};
  GtkToggleButton *mask{};
  gtk::connections links{};
  std::shared_ptr<canvas_claim> claim{};
  std::shared_ptr<edit_session::snapshot> pending{};
  std::function<void ()> cancel{};
  std::optional<picker_values> reading{};
  std::optional<scope_counts> counts{};
  std::optional<gesture> editing{};
  std::optional<int> resizing{};
  std::optional<viewport> panning{};
  bool bound = true, hover = false, creating = false;
  int axis = 0, selected = -1;
  zone_axis selection{};
  viewport view{};
  knot cursor{};
  double radius = .125;

  controls (const panel_context &ctx, instance_id id, colorzones_services host)
      : context (ctx), id (id), services (std::move (host))
  {
  }

  void
  redraw () const
  {
    gtk_widget_queue_draw (area);
    gtk_widget_queue_draw (strip);
  }

  bool
  by_area () const
  {
    return gtk_check_button_get_active (brush);
  }
  bool
  pan () const
  {
    return services.force_pan && services.force_pan ();
  }

  void
  draw (const paint_context &ctx, bool bar) const
  {
    const auto *item = bound ? context.find (id) : nullptr;
    if (!item)
      return;
    const auto p = item->params.as<settings> ();
    const graph g (ctx.width, ctx.height, view);
    auto *cr = ctx.cr;
    cairo_translate (cr, 5, 5);
    const auto factor = context.preferences ? context.preferences->get (bg_sat)
                                            : bg_sat.initial;
    const int rows = bar ? 1 : 36;
    const std::unique_ptr<cairo_surface_t, decltype (&cairo_surface_destroy)>
        cells (cairo_image_surface_create (CAIRO_FORMAT_RGB24, 64, rows),
               cairo_surface_destroy);
    if (cairo_surface_status (cells.get ()))
      throw std::bad_alloc ();
    Halide::Runtime::Buffer<uint32_t, 2> colors (
        static_cast<uint32_t *> (
            static_cast<void *> (cairo_image_surface_get_data (cells.get ()))),
        64, rows);
    const bool picked = reading && reading->mean[0] != 0;
    if (dt_hl_colorzones_graph_cpu (int (p.channel), axis, 1 / view.zoom,
                                    view.origin.x, view.origin.y, factor,
                                    picked ? reading->mean[1] : -1.f,
                                    picked ? reading->mean[2] : 0.f, colors))
      throw std::runtime_error ("cannot draw color zones");
    cairo_save (cr);
    cairo_surface_mark_dirty (cells.get ());
    cairo_scale (cr, g.w / 64, g.h / rows);
    cairo_set_source_surface (cr, cells.get (), 0, 0);
    cairo_pattern_set_filter (cairo_get_source (cr), CAIRO_FILTER_NEAREST);
    cairo_paint (cr);
    cairo_restore (cr);
    cairo_save (cr);
    cairo_rectangle (cr, 0, 0, g.w, g.h);
    cairo_clip (cr);
    if (item->enabled)
      {
        if (pending)
          {
            if (services.live)
              for (const auto &live : services.live ())
                g.marker (cr, { live, p.channel }, true);
            if (reading)
              g.marker (cr, { *reading, p.channel }, false);
          }
        else if (counts && !bar)
          g.histogram (cr, *counts, int (p.channel));
      }
    if (bar)
      {
        cairo_restore (cr);
        return;
      }
    for (int i = 1; i <= 3; ++i)
      {
        cairo_set_source_rgba (cr, .7, .7, .7, i == 3 ? 1 : .3);
        cairo_set_line_width (cr, 2);
        g.plot (cr, p, (axis + i) % 3);
        cairo_stroke (cr);
      }
    cairo_set_line_width (cr, 1);
    if (by_area () && hover && selected < 0)
      {
        for (const double y : { 1., 0. })
          {
            auto q = p;
            zone_curve (q, axis).brush (
                { cursor.x, view.origin.y + y / view.zoom },
                radius / view.zoom);
            g.plot (cr, q, axis, y == 0);
          }
        cairo_set_source_rgba (cr, .7, .7, .7, .6);
        cairo_fill (cr);
        const auto value = spline (p.curves[axis], p.methods[axis], cursor.x,
                                   p.sampling (axis));
        cairo_set_source_rgba (cr, .9, .9, .9, .5);
        cairo_arc (cr, g.x (cursor.x), g.y (value), radius * g.w, 0, 2 * G_PI);
        cairo_stroke (cr);
      }
    cairo_restore (cr);
    if (pan ())
      {
        cairo_set_source_rgba (cr, .1, .1, .1, .5);
        cairo_set_font_size (cr, g.w * .055);
        cairo_move_to (cr, 4, g.h - 5);
        cairo_show_text (cr, std::format ("{} {} x: {} y: {}", _ ("zoom:"),
                                          int ((view.zoom - 1) * 100),
                                          int (view.origin.x * 100),
                                          int (view.origin.y * 100))
                                 .c_str ());
      }
    cairo_set_line_width (cr, 1);
    for (int i = 0; i < int (p.curves[axis].size ()); ++i)
      {
        const auto point = p.curves[axis][i];
        const double shade = selected == i ? .9 : .6;
        cairo_set_source_rgb (cr, shade, shade, shade);
        const double x = g.x (point.x);
        cairo_arc (cr, x, g.y (point.y), selected == i ? 4 : 3, 0, 2 * G_PI);
        cairo_stroke (cr);
        if (by_area ())
          {
            cairo_move_to (cr, x - 3.5, g.h + 4);
            cairo_line_to (cr, x, g.h - 3);
            cairo_line_to (cr, x + 3.5, g.h + 4);
            cairo_close_path (cr);
            if (selected == i)
              cairo_fill (cr);
            else
              cairo_stroke (cr);
          }
      }
  }

  void
  stop_pick ()
  {
    pending.reset ();
    if (auto stop = std::exchange (cancel, {}))
      stop ();
    reading.reset ();
    gtk_widget_remove_css_class (picker, "active");
    gtk_widget_remove_css_class (create, "active");
    redraw ();
  }

  void
  close ()
  {
    stop_pick ();
    gtk_toggle_button_set_active (mask, false);
    claim.reset ();
  }

  void
  submit (const settings &p)
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ .target = id,
                                            .params = p,
                                            .drag = editing,
                                            .enable = activation::always });
  }

  void
  pick (bool edit, sample_extent size)
  {
    const bool off = pending && edit == creating;
    close ();
    const auto *item = context.find (id);
    if (off || !services.pick || !item)
      return;
    if (!edit && !item->enabled
        && context.actions.send (context.editor.id (), set_enabled{ id, true })
               == action_result::rejected)
      return;
    creating = edit;
    gtk_widget_add_css_class (edit ? create : picker, "active");
    pending
        = std::make_shared<edit_session::snapshot> (context.editor.current ());
    auto stop = services.pick (
        id, size, edit,
        [this, weak = std::weak_ptr (pending),
         edit] (const picker_values *value, GdkModifierType mods)
          {
            const auto request = weak.lock ();
            if (!request)
              return;
            const auto keep = shared_from_this ();
            auto p = context.find<settings> (id);
            if (!value || !p || *request != context.editor.current ())
              return stop_pick ();
            reading = *value;
            if (edit)
              {
                const int direction = mods == GDK_CONTROL_MASK ? 1
                                      : mods == GDK_SHIFT_MASK ? -1
                                                               : 0;
                zone_curve (*p, axis).create ({ *value, p->channel },
                                              direction);
                p->methods[axis] = interpolation::catmull_rom;
                submit (*p);
                *request = context.editor.current ();
              }
            redraw ();
          });
    if (pending)
      cancel = std::move (stop);
  }

  void
  preview ()
  {
    const auto *item = context.find (id);
    if (!item || !gtk_toggle_button_get_active (mask))
      {
        claim.reset ();
        return;
      }
    if (context.may_display_mask
        && !context.may_display_mask (
            id,
            _ ("cannot display masks when the blending mask is displayed")))
      return close ();
    stop_pick ();
    if (!item->enabled
        && context.actions.send (context.editor.id (), set_enabled{ id, true })
               == action_result::rejected)
      return close ();
    claim = context.take_canvas (
        { .view =
              [this] (render_options &o)
            {
              if (const auto *entry = context.find (id);
                  entry && entry->enabled)
                {
                  o.view = view_of<settings> (
                      id, colorzones_view{ zone_axis (axis) });
                  o.show_mask = true;
                }
            },
          .ended = [this] { gtk_toggle_button_set_active (mask, false); } });
    if (claim && claim->active ())
      claim->render ();
    else
      close ();
  }

  graph
  geometry () const
  {
    return { gtk_widget_get_width (area), gtk_widget_get_height (area), view };
  }

  void
  resize (int height, bool save)
  {
    const int h
        = std::clamp (height, graph_height.minimum, graph_height.maximum);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (area), h);
    if (save && context.preferences)
      context.preferences->set (graph_height, h);
  }

  void
  update (const instance &item)
  {
    auto p = item.params.as<settings> ();
    if (!item.enabled || p.channel != selection)
      close ();
    selection = p.channel;
    if (selected >= int (p.curves[axis].size ()))
      selected = -1;
    bauhaus::set_choice (method, int (p.methods[axis]));
    redraw ();
  }

  void
  finish (bool abort)
  {
    if (const auto start = std::exchange (resizing, {}))
      resize (abort ? *start
                    : gtk_drawing_area_get_content_height (
                          GTK_DRAWING_AREA (area)),
              !abort);
    if (auto initial = std::exchange (panning, {}); initial && abort)
      {
        view = *initial;
        redraw ();
      }
    if (const auto token = std::exchange (editing, {}))
      context.actions.send (token->session, end_drag{ *token, abort });
  }

  void
  motion (pointer_sample pointer)
  {
    auto p = context.find<settings> (id);
    if (!p)
      return;
    const auto g = geometry ();
    cursor = view.position (g.pointer (pointer));
    hover = pointer.y <= g.h;
    const bool handle = pointer.y >= g.h + 5;
    gtk_widget_set_cursor_from_name (area, handle ? "ns-resize" : nullptr);
    selected = handle || (by_area () && hover)
                   ? -1
                   : zone_curve (*p, axis).nearest (cursor, .04 / view.zoom,
                                                    by_area ());
    if (selected >= 0)
      gtk_widget_grab_focus (area);
    gtk_widget_queue_draw (area);
  }

  void
  drag (drag_phase phase, pointer_sample pointer)
  {
    if (phase == drag_phase::end || phase == drag_phase::cancel)
      return finish (phase == drag_phase::cancel);
    auto p = context.find<settings> (id);
    if (!p)
      return;
    const auto g = geometry ();
    auto tool = zone_curve (*p, axis);
    if (phase == drag_phase::begin)
      {
        motion (pointer);
        gtk_widget_grab_focus (area);
        if (pointer.y >= g.h + 5)
          {
            resizing = gtk_widget_get_height (area);
            return;
          }
        if (pan ())
          {
            panning = view;
            return;
          }
        const bool insert = pointer.modifiers == GDK_CONTROL_MASK
                            && (selected < 0 || by_area ());
        if (insert)
          {
            const auto y = spline (tool.points, p->methods[axis], cursor.x,
                                   p->sampling (axis));
            if (y < view.origin.y || y > view.origin.y + 1 / view.zoom)
              return;
            selected = tool.insert ({ cursor.x, y });
            if (selected < 0)
              return;
          }
        editing = context.actions.begin (context.editor.id (), id);
        if (editing && insert)
          {
            stop_pick ();
            submit (*p);
          }
        return;
      }

    if (resizing)
      return resize (int (pointer.y) + 2, false);
    if (panning)
      {
        view.focus (cursor, g.pointer (pointer));
        return redraw ();
      }
    if (!editing)
      return;
    const auto previous
        = std::exchange (cursor, view.position (g.pointer (pointer)));
    if (selected >= 0)
      {
        const auto speed = _speed (pointer.modifiers);
        tool.move (selected, { (cursor.x - previous.x) * speed,
                               (cursor.y - previous.y) * speed });
      }
    else if (by_area ())
      tool.brush (cursor, radius / view.zoom);
    else
      {
        selected = tool.insert (cursor);
        if (selected < 0)
          return;
      }
    stop_pick ();
    submit (*p);
  }

  bool
  nudge (knot step, GdkModifierType mods)
  {
    auto p = context.find<settings> (id);
    if (!p || selected < 0 || selected >= int (p->curves[axis].size ()))
      return false;
    const double factor = .001 * _speed (mods);
    zone_curve (*p, axis).move (selected,
                                { step.x * factor, step.y * factor });
    stop_pick ();
    submit (*p);
    return true;
  }

  bool
  scroll (pointer_sample pointer, double dy)
  {
    auto p = context.find<settings> (id);
    if (!p || !dy || editing)
      return false;
    if (pointer.modifiers == GDK_ALT_MASK)
      gtk_notebook_set_current_page (
          tabs, std::clamp (axis + (dy > 0 ? 1 : -1), 0, 2));
    else if (pointer.modifiers == (GDK_SHIFT_MASK | GDK_ALT_MASK))
      resize (gtk_widget_get_height (area) + int (dy), true);
    else if (pan ())
      {
        const auto at = geometry ().pointer (pointer);
        const auto fixed = view.position (at);
        view.zoom = std::clamp (view.zoom * (1 - .1 * dy), 1., 65536.);
        view.focus (fixed, at);
        redraw ();
      }
    else if (by_area ())
      {
        radius = std::clamp (radius * (1 - .1 * dy),
                             .2 / p->curves[axis].size (), 1.);
        stop_pick ();
      }
    else
      return nudge ({ 0, -dy }, pointer.modifiers);
    return true;
  }

  void
  remove (pointer_sample pointer, bool reset)
  {
    auto p = context.find<settings> (id);
    if (!p || pan () || pointer.y >= geometry ().h + 5)
      return;
    if (reset)
      {
        p->curves[axis] = p->neutral ();
        p->methods[axis] = interpolation::catmull_rom;
      }
    else
      {
        motion (pointer);
        if (selected < 0)
          return;
        zone_curve (*p, axis).remove (selected,
                                      pointer.modifiers == GDK_CONTROL_MASK);
      }
    selected = -1;
    stop_pick ();
    submit (*p);
  }

  void
  bind_graph ()
  {
    gtk_widget_set_focusable (area, true);
    bind_input (
        area,
        { .drag
          = [this] (drag_phase phase, pointer_sample p) { drag (phase, p); },
          .motion = [this] (pointer_sample p) { motion (p); },
          .leave =
              [this]
            {
              hover = false;
              selected = -1;
              gtk_widget_queue_draw (area);
            },
          .secondary = [this] (pointer_sample p) { remove (p, false); },
          .scroll = [this] (pointer_sample p, double, double dy)
            { return scroll (p, dy); },
          .key =
              [this] (guint key, GdkModifierType mods)
            {
              switch (key)
                {
                case GDK_KEY_Left:
                case GDK_KEY_KP_Left:
                  return nudge ({ -1, 0 }, mods);
                case GDK_KEY_Right:
                case GDK_KEY_KP_Right:
                  return nudge ({ 1, 0 }, mods);
                case GDK_KEY_Up:
                case GDK_KEY_KP_Up:
                  return nudge ({ 0, 1 }, mods);
                case GDK_KEY_Down:
                case GDK_KEY_KP_Down:
                  return nudge ({ 0, -1 }, mods);
                default:
                  return false;
                }
            },
          .double_click = [this] (pointer_sample p) { remove (p, true); },
          .discrete = true });
    bind_input (strip, { .double_click = [this] (pointer_sample)
                           {
                             view = {};
                             redraw ();
                           } });
  }

  void
  build_tabs (GtkBox *box)
  {
    auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
    gtk_box_prepend (box, GTK_WIDGET (row));
    tabs = GTK_NOTEBOOK (gtk_notebook_new ());
    gtk_widget_add_css_class (GTK_WIDGET (tabs), "operation-tabs");
    gtk_notebook_set_show_border (tabs, false);
    gtk_widget_set_hexpand (GTK_WIDGET (tabs), true);
    gtk_box_append (row, GTK_WIDGET (tabs));
    for (const char *title : { _ ("lightness"), _ ("chroma"), _ ("hue") })
      {
        auto *page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
        gtk_notebook_append_page (tabs, page, gtk_label_new (title));
        g_object_set (gtk_notebook_get_page (tabs, page), "tab-expand", TRUE,
                      "tab-fill", TRUE, nullptr);
      }
    if (context.preferences)
      axis = context.preferences->get (active_tab);
    gtk_notebook_set_current_page (tabs, axis);
    links.push_back (
        gtk::connect (tabs, "switch-page",
                      [this] (GtkNotebook *, GtkWidget *, guint page)
                        {
                          finish (true);
                          stop_pick ();
                          selected = -1;
                          axis = int (page);
                          if (context.preferences)
                            context.preferences->set (active_tab, axis);
                          if (const auto *item = context.find (id))
                            update (*item);
                          if (claim)
                            claim->render ();
                        }));

    picker = bauhaus::picker_button (_ ("show color"));
    create = bauhaus::picker_button (_ ("create curve"));
    auto *plus = gtk_label_new ("+");
    gtk_widget_set_can_target (plus, false);
    gtk_widget_set_halign (plus, GTK_ALIGN_START);
    gtk_widget_set_valign (plus, GTK_ALIGN_START);
    auto *overlay = gtk_overlay_new ();
    auto icon = gtk::hold (gtk_button_get_child (GTK_BUTTON (create)));
    gtk_button_set_child (GTK_BUTTON (create), overlay);
    gtk_overlay_set_child (GTK_OVERLAY (overlay), icon.get ());
    gtk_overlay_add_overlay (GTK_OVERLAY (overlay), plus);
    gtk_widget_set_tooltip_text (picker,
                                 _ ("pick GUI color from image\nctrl+click or "
                                    "right-click to select an area"));
    gtk_widget_set_tooltip_text (
        create, _ ("create a curve based on an area from the image\ndrag to "
                   "create a flat curve\nctrl+drag to create a positive "
                   "curve\nshift+drag to create a negative curve"));
    if (!services.pick && context.pick_area && context.cancel_pick)
      services.pick = [this] (instance_id target, sample_extent size,
                              bool edit, auto receive)
        {
          auto *button = edit ? create : picker;
          context.pick_area (
              { .button = button,
                .id = target,
                .space = measurement_space::lch,
                .extent = size,
                .grid
                = edit ? measurement_grid::native : measurement_grid::preview,
                .canceled = [receive] { receive (nullptr, {}); } },
              [receive]
                {
                  return [receive] (const picked_colors &v)
                    { receive (&v.input, v.modifiers); };
                });
          return [this, button] { context.cancel_pick (button); };
        };
    for (auto *button : { picker, create })
      {
        gtk_widget_set_sensitive (button, bool (services.pick));
        gtk_box_append (row, button);
      }
    links.push_back (gtk::connect (create, "clicked", [this]
                                     { pick (true, sample_extent::area); }));
    links.push_back (gtk::connect (
        picker, "clicked",
        [this]
          {
            auto *seat = gdk_display_get_default_seat (
                gtk_widget_get_display (picker));
            auto *keyboard = seat ? gdk_seat_get_keyboard (seat) : nullptr;
            const bool area = keyboard
                              && (gdk_device_get_modifier_state (keyboard)
                                  & GDK_CONTROL_MASK);
            pick (false, area ? sample_extent::area : sample_extent::point);
          }));
    bind_input (picker, { .secondary = [this] (pointer_sample)
                            { pick (false, sample_extent::area); },
                          .capture = true });
  }
};
}

panel_content
colorzones_panel (const panel_context &context, instance_id id,
                  colorzones_services services)
{
  auto result = field_panel (context, id);
  gtk_widget_set_margin_start (result.widget, 9);
  gtk_widget_set_margin_end (result.widget, 9);
  auto *box = GTK_BOX (result.widget);
  auto state = std::make_shared<controls> (context, id, std::move (services));
  auto *s = state.get ();
  const int height = context.preferences
                         ? context.preferences->get (graph_height)
                         : graph_height.initial;
  s->area
      = drawing_area (_ ("color zones graph"), 0, height,
                      [state] (const auto &ctx) { state->draw (ctx, false); });
  s->strip
      = drawing_area (_ ("selection range"), 0, 20,
                      [state] (const auto &ctx) { state->draw (ctx, true); });
  s->bind_graph ();
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_box_prepend (box, GTK_WIDGET (row));
  gtk_box_prepend (box, s->strip);
  gtk_box_prepend (box, s->area);
  s->build_tabs (box);

  s->brush = GTK_CHECK_BUTTON (
      gtk_check_button_new_with_label (_ ("edit by area")));
  gtk_widget_set_tooltip_text (GTK_WIDGET (s->brush),
                               _ ("edit the curve nodes by area"));
  gtk_widget_set_hexpand (GTK_WIDGET (s->brush), true);
  gtk_box_append (row, GTK_WIDGET (s->brush));
  s->links.push_back (gtk::connect (s->brush, "toggled",
                                    [s]
                                      {
                                        s->selected = -1;
                                        s->redraw ();
                                      }));
  auto *mask = toggle_button (
      _ ("display selection"),
      [] (const paint_context &ctx)
        {
          cairo_rectangle (ctx.cr, 0, 0, ctx.width, ctx.height);
          cairo_arc (ctx.cr, ctx.width / 2., ctx.height / 2., ctx.height * .35,
                     0, 2 * G_PI);
          cairo_set_fill_rule (ctx.cr, CAIRO_FILL_RULE_EVEN_ODD);
          cairo_fill (ctx.cr);
        });
  s->mask = GTK_TOGGLE_BUTTON (mask);
  gtk_widget_add_css_class (mask, "flat");
  gtk_widget_set_sensitive (mask, bool (context.take_canvas));
  gtk_box_append (row, mask);
  if (context.take_canvas)
    s->links.push_back (
        gtk::connect (mask, "toggled", [s] { s->preview (); }));

  const auto &spec = slider_spec (settings::name, "lightness_interpolation");
  std::vector<bauhaus::option> options;
  for (const auto *label : spec.choices)
    options.push_back ({ int (options.size ()), _ (label) });
  s->method = bauhaus::chooser (
      _ (spec.label), options, 1,
      [weak = std::weak_ptr (state)] (int method)
        {
          if (auto self = weak.lock (); self && self->bound)
            if (auto p = self->context.find<settings> (self->id))
              {
                self->stop_pick ();
                p->methods[self->axis] = interpolation (method);
                self->submit (*p);
              }
        },
      1);
  gtk_widget_set_tooltip_text (s->method, _ (spec.tooltip));
  gtk_box_append (box, s->method);
  s->links.push_back (gtk::connect (box, "unmap", [s] { s->close (); }));
  auto *focus = gtk_event_controller_focus_new ();
  s->links.push_back (gtk::connect (focus, "leave",
                                    [s]
                                      {
                                        if (s->claim)
                                          s->close ();
                                      }));
  gtk_widget_add_controller (result.widget, focus);
  s->update (present (context.find (id)));
  result.refresh
      = [state, refresh = std::move (result.refresh)] (const instance &item)
    {
      if (!state->bound)
        return;
      refresh (item);
      state->update (item);
    };
  result.input_histogram = [state] (const scope_counts *counts)
    {
      if (!state->bound)
        return;
      state->counts = counts ? std::optional (*counts) : std::nullopt;
      state->redraw ();
    };
  if (!s->services.live)
    {
      auto live = std::make_shared<std::vector<picker_values>> ();
      s->services.live = [live] { return *live; };
      result.samples = [state, live] (std::span<const picker_values> working,
                                      std::span<const picker_values>)
        {
          if (!state->bound)
            return;
          live->clear ();
          const auto profile = state->context.editor.current ()->working;
          for (const auto &sample : working)
            live->push_back (_lch (sample, profile));
          state->redraw ();
        };
    }
  result.reset = [state]
    {
      if (!state->bound)
        return;
      state->finish (true);
      state->view = {};
      state->radius = .125;
      state->selected = -1;
      gtk_check_button_set_active (state->brush, false);
      state->close ();
    };
  result.unbind = [state, unbind = std::move (result.unbind)]
    {
      state->bound = false;
      state->links.clear ();
      state->close ();
      for (auto *widget : { state->picker, state->area, state->strip })
        unbind_input (widget);
      state->finish (true);
      unbind ();
    };
  bind_tabs (result, context, id, s->tabs,
             { .elements = colorzones_actions () });
  return result;
}

panel_content
colorzones_panel (const panel_context &context, instance_id id)
{
  return colorzones_panel (context, id, { .force_pan = context.force_pan });
}
}
