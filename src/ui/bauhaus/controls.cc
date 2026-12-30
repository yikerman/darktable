/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/bauhaus/controls.h"
#include "ui/bauhaus/calculator.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"

#include <algorithm>
#include <array>
#include <clocale>
#include <cmath>
#include <glib/gi18n.h>
#include <memory>
#include <stdexcept>
#include <utility>

namespace dt::bauhaus
{
namespace
{
constexpr double margin = 7;
constexpr int picker_width = 26;

static int
_click_time (GtkWidget *widget)
{
  int delay;
  g_object_get (gtk_widget_get_settings (widget), "gtk-double-click-time",
                &delay, nullptr);
  return delay;
}

static void
_reset (GtkWidget *widget, GdkModifierType mods)
{
  if (mods == GDK_CONTROL_MASK)
    if (auto *action = gtk::attached<std::function<bool ()>> (widget);
        action && *action)
      {
        auto apply = *action;
        if (apply ())
          return;
      }
  reset (widget);
}

struct control : std::enable_shared_from_this<control>
{
  limits bounds;
  std::vector<double> reset, values, initial;
  std::vector<stop> gradient;
  std::shared_ptr<const range_change> changed;
  GtkWidget *track;
  GtkSpinButton *spin;
  std::size_t selected = 0;
  double start_x = 0;
  bool syncing = false;
  bool moved = false, relative = false, editing = false;
  double minimum, maximum, anchor;
  GtkPopover *popup;
  GtkLabel *title, *value;
  GtkWidget *canvas;
  gtk::source click;

  std::pair<double, double>
  track_limits () const
  {
    // numeric entry can extend the track, but a drag must keep its
    // original coordinate system until release, including on refresh
    const auto &v = initial.empty () ? values : initial;
    return { std::min (minimum, v.front ()), std::max (maximum, v.back ()) };
  }

  double
  fraction (double value) const
  {
    const auto [lo, hi] = track_limits ();
    const auto x = std::clamp ((value - lo) / (hi - lo), 0., 1.);
    return bounds.logarithmic ? std::log10 (999 * x + 1) / 3 : x;
  }

  double
  at (double position) const
  {
    const auto [lo, hi] = track_limits ();
    const auto x = std::clamp (position, 0., 1.);
    const auto v = bounds.logarithmic ? (std::pow (1000., x) - 1) / 999 : x;
    return std::clamp (bounds.quantize (std::lerp (lo, hi, v)), lo, hi);
  }

  double
  track_width () const
  {
    return std::max (1., gtk_widget_get_width (track) - 2 * margin);
  }

  double
  header_midpoint () const
  {
    return gtk_widget_get_height (GTK_WIDGET (title)) / 2.;
  }

  void
  check (const std::vector<double> &v) const
  {
    if (v.empty () || v.size () != reset.size () || !std::ranges::is_sorted (v)
        || !std::ranges::all_of (
            v, [&] (double x) { return x >= bounds.min && x <= bounds.max; }))
      throw std::invalid_argument ("invalid slider values");
  }

  void
  refresh ()
  {
    const double lo = selected ? values[selected - 1] : bounds.min;
    const double hi
        = selected + 1 < values.size () ? values[selected + 1] : bounds.max;
    syncing = true;
    if (!editing)
      {
        gtk_spin_button_set_range (spin, lo, hi);
        gtk_spin_button_set_value (spin, values[selected]);
      }
    else
      gtk_widget_queue_draw (canvas);
    const auto display = format (values[selected]);
    gtk_label_set_text (value, display.c_str ());
    syncing = false;
    gtk_accessible_update_property (
        GTK_ACCESSIBLE (track), GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, lo,
        GTK_ACCESSIBLE_PROPERTY_VALUE_MAX, hi,
        GTK_ACCESSIBLE_PROPERTY_VALUE_NOW, values[selected],
        GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, display.c_str (), -1);
    gtk_widget_queue_draw (track);
  }

  void
  notify (drag_phase phase)
  {
    // a listener may replace its own binding or synchronously refresh the
    // field
    if (auto callback = changed; *callback)
      {
        const auto snapshot = values;
        (*callback) (phase, snapshot);
      }
  }

  void
  begin ()
  {
    initial = values;
    notify (drag_phase::begin);
  }

  void
  update (std::vector<double> next)
  {
    if (initial.empty () || next == values)
      return;
    values = std::move (next);
    refresh ();
    notify (drag_phase::update);
  }

  void
  finish (drag_phase phase)
  {
    if (initial.empty ())
      return;
    if (phase == drag_phase::cancel)
      values.swap (initial);
    click = {};
    initial.clear ();
    refresh ();
    notify (phase);
  }

  std::vector<double>
  adjusted (double value) const
  {
    auto next = values;
    const auto lo = selected ? next[selected - 1] : bounds.min;
    const auto hi
        = selected + 1 < next.size () ? next[selected + 1] : bounds.max;
    next[selected] = std::clamp (value, lo, hi);
    return next;
  }

  void
  commit (std::vector<double> next)
  {
    if (!initial.empty () || next == values)
      return;
    begin ();
    update (std::move (next));
    finish (drag_phase::end);
  }

  void
  detach ()
  {
    if (editing)
      close (false);
    else
      finish (click ? drag_phase::end : drag_phase::cancel);
  }

  void
  zoom (double delta)
  {
    const auto [lo, hi] = track_limits ();
    auto v = values[selected];
    if (delta == 0)
      {
        const bool full = lo == bounds.min && hi == bounds.max;
        minimum = full ? bounds.soft_min : bounds.min;
        maximum = full ? bounds.soft_max : bounds.max;
      }
    else
      {
        const double scale = std::exp2 (delta / 2);
        const auto a = v + scale * (lo - v), b = v + scale * (hi - v);
        if (a < bounds.min || b > bounds.max || b - a < 10 * resolution ())
          return;
        minimum = a;
        maximum = b;
      }
    if (editing)
      anchor = fraction (v);
    refresh ();
  }

  double
  resolution () const
  {
    return std::pow (10., -double (bounds.digits));
  }

  double
  step () const
  {
    const auto [lo, hi] = track_limits ();
    return bounds.increment (lo, hi);
  }

  void
  adjust (double steps, GdkModifierType mods)
  {
    if (!steps)
      return;
    const auto [lo, hi] = track_limits ();
    const auto x = bounds.stepped (values[selected], steps, lo, hi, mods);
    if (initial.empty ())
      commit (adjusted (x));
    else
      update (adjusted (x));
  }

  void
  complete_click ()
  {
    if (click)
      finish (drag_phase::end);
  }

  bool
  band () const
  {
    return gtk_widget_has_css_class (track, "mask-range");
  }

  bool
  upper (std::size_t index) const
  {
    return (index == 1 || index == 2)
           != bool (gtk_widget_has_css_class (track, "mask-reversed"));
  }

  void
  select (pointer_sample sample)
  {
    // zero-width feathers put two markers at one x. the y coordinate
    // distinguishes the two edges (dtgtk/gradientslider.c:291-317)
    const bool top = sample.y <= gtk_widget_get_height (track) * .5;
    const bool paired = band ();
    const auto width = track_width ();
    const auto rank = [&] (std::size_t i)
      {
        return std::pair{ paired && upper (i) != top,
                          std::abs (margin + fraction (values[i]) * width
                                    - sample.x) };
      };
    selected = 0;
    for (std::size_t i = 1; i < values.size (); ++i)
      if (rank (i) < rank (selected))
        selected = i;
    refresh ();
  }

  void
  drag (drag_phase phase, pointer_sample sample, bool header)
  {
    const auto width = track_width ();
    if (phase == drag_phase::begin)
      {
        complete_click ();
        gtk_widget_grab_focus (track);
        start_x = sample.x;
        moved = false;
        relative
            = sample.modifiers || (header && sample.y < header_midpoint ());
        select (sample);
        begin ();
      }
    if (initial.empty () || editing)
      return;
    if (phase == drag_phase::cancel)
      return finish (phase);
    const auto [lo, hi] = track_limits ();
    if (sample.x != start_x)
      moved = true;
    if (sample.modifiers && !relative)
      {
        relative = true;
        start_x = sample.x;
      }
    if (relative)
      {
        const double unit = width * step () / (hi - lo);
        const auto steps = std::floor ((sample.x - start_x) / unit);
        start_x += steps * unit;
        adjust (steps, sample.modifiers);
      }
    else
      update (adjusted (at ((sample.x - margin) / width)));
    if (phase != drag_phase::end || initial.empty ())
      return;
    if (moved || sample.source != GDK_SOURCE_MOUSE)
      return finish (phase);
    // the first press previews immediately. only release it to undo
    // history after GTK can no longer recognize a double click
    click = gtk::after (_click_time (track),
                        [weak = weak_from_this ()]
                          {
                            if (auto self = weak.lock ())
                              self->finish (drag_phase::end);
                          });
  }

  void
  reset_zoom ()
  {
    minimum = bounds.soft_min;
    maximum = bounds.soft_max;
  }

  void
  restore ()
  {
    reset_zoom ();
    if (reset == values)
      refresh ();
    else
      commit (reset);
  }

  bool
  key (guint key, GdkModifierType mods)
  {
    if (click && key == GDK_KEY_Escape)
      {
        finish (drag_phase::cancel);
        return true;
      }
    complete_click ();
    if (!initial.empty () && !editing)
      return false;
    switch (key)
      {
      case GDK_KEY_Right:
      case GDK_KEY_KP_Right:
      case GDK_KEY_KP_Up:
      case GDK_KEY_Up:
        adjust (1, mods);
        break;
      case GDK_KEY_Left:
      case GDK_KEY_KP_Left:
      case GDK_KEY_KP_Down:
      case GDK_KEY_Down:
        adjust (-1, mods);
        break;
      case GDK_KEY_Home:
      case GDK_KEY_End:
        if (editing)
          update (adjusted (key == GDK_KEY_Home ? track_limits ().first
                                                : track_limits ().second));
        else
          commit (adjusted (key == GDK_KEY_Home ? bounds.min : bounds.max));
        break;
      case GDK_KEY_Page_Up:
      case GDK_KEY_Page_Down:
        if (editing)
          adjust (key == GDK_KEY_Page_Up ? 1 : -1, mods);
        else
          {
            selected = (selected
                        + (key == GDK_KEY_Page_Up ? 1 : values.size () - 1))
                       % values.size ();
            refresh ();
          }
        break;
      case GDK_KEY_BackSpace:
        if (editing)
          return false;
        restore ();
        break;
      case GDK_KEY_Escape:
        if (!editing)
          return false;
        close (false);
        break;
      case GDK_KEY_Return:
      case GDK_KEY_KP_Enter:
        if (!editing)
          open ();
        else
          {
            const char *text = gtk_editable_get_text (GTK_EDITABLE (spin));
            if (*text)
              {
                const auto x = calculate (values[selected], text);
                if (!bounds.accepts (x))
                  {
                    close (false);
                    break;
                  }
                if (std::isfinite (x))
                  update (adjusted (bounds.quantize (x)));
              }
            close (true);
          }
        break;
      default:
        return false;
      }
    return true;
  }

  std::string
  format (double x) const
  {
    if (bounds.strict_entry && !bounds.digits && std::trunc (x) != x)
      return std::format ("{}", x);
    auto number = std::format (
        "{}{:.{}f}",
        bounds.min < 0 && bounds.max > 0 && !std::signbit (x) ? "+" : "", x,
        bounds.digits);
    if (bounds.digits)
      number.replace (number.find ('.'), 1, std::localeconv ()->decimal_point);
    if (!bounds.suffix.empty ())
      number += _ (bounds.suffix.c_str ());
    return number;
  }

  bool
  tooltip (GtkWidget *box, int x, int y, bool keyboard, GtkTooltip *tip) const
  {
    graphene_rect_t rect;
    if (keyboard || !initial.empty ()
        || !gtk_widget_compute_bounds (track, box, &rect) || x < rect.origin.x
        || x >= rect.origin.x + rect.size.width)
      return false;

    const auto position = (x - rect.origin.x - margin) / track_width ();
    const char *base = gtk_widget_get_tooltip_markup (box);
    std::string markup = base ? base : "";
    if (y >= rect.origin.y - header_midpoint ()
        && y < rect.origin.y + rect.size.height && position >= 0
        && position <= 1)
      {
        g_autofree char *formatted = g_markup_printf_escaped (
            "<b>%s</b>", format (at (position)).c_str ());
        if (!markup.empty ())
          markup += '\n';
        markup += formatted;
      }
    const auto [lo, hi] = track_limits ();
    if ((position <= .1 || position >= .9)
        && (lo != bounds.min || hi != bounds.max))
      {
        g_autofree char *guidance = g_markup_printf_escaped (
            _ ("%sright-click to type a specific value between <b>%s</b> and "
               "<b>%s</b>"
               "\nor hold ctrl+shift while dragging to ignore soft limits."),
            markup.empty () ? "" : "\n\n", format (bounds.min).c_str (),
            format (bounds.max).c_str ());
        markup += guidance;
      }
    if (markup.empty ())
      return false;
    gtk_tooltip_set_markup (tip, markup.c_str ());
    return true;
  }

  bool
  circle () const
  {
    const auto [lo, hi] = track_limits ();
    return bounds.suffix == "°" && hi - lo == 360;
  }

  void
  open ()
  {
    complete_click ();
    if (!initial.empty ())
      return;
    gtk_widget_grab_focus (track);
    anchor = fraction (values[selected]);
    editing = true;
    begin ();
    if (!editing)
      return;
    const int width = gtk_widget_get_width (track);
    gtk_widget_set_size_request (canvas, width, width);
    const GdkRectangle point{ width / 2, 0, 1, 1 };
    gtk_popover_set_pointing_to (popup, &point);
    gtk_popover_popup (popup);
    gtk_widget_grab_focus (GTK_WIDGET (spin));
    gtk_editable_set_text (GTK_EDITABLE (spin), "");
  }

  void
  close (bool accept)
  {
    if (!std::exchange (editing, false))
      return;
    syncing = true;
    gtk_popover_popdown (popup);
    if (gtk_widget_get_mapped (track))
      gtk_widget_grab_focus (track);
    syncing = false;
    finish (accept ? drag_phase::end : drag_phase::cancel);
  }

  void
  preview (pointer_sample p)
  {
    if (!editing)
      return;
    const double width
        = std::max (1, gtk_widget_get_width (canvas) - 2 * int (margin));
    const double height = gtk_widget_get_height (canvas);
    const double x = (p.x - margin) / width;
    double position;
    if (circle ())
      {
        const double a = .5 - x, b = .5 - p.y / height;
        if (std::hypot (a, b) < .25)
          return;
        position = .5 - std::atan2 (a, b) / (2 * G_PI);
      }
    else
      {
        const double y
            = std::clamp ((p.y - header_height ())
                              / std::max (1., height - header_height ()),
                          0., 1.);
        const auto [lo, hi] = track_limits ();
        const auto scale = 5 * resolution () / (hi - lo);
        // inverse of the quadratic blend of full and magnified scales
        position = anchor
                   + (x - std::lerp (anchor, .5, y * y))
                         / std::lerp (1., .5 / scale, y * y);
      }
    update (adjusted (at (position)));
  }

  double
  header_height () const
  {
    return gtk_widget_get_height (GTK_WIDGET (title))
           + gtk_widget_get_height (track);
  }

  void
  marker_path (cairo_t *cr, double r) const
  {
    const auto *shape = gtk::attached<marker> (gtk_widget_get_root (track));
    switch (shape ? *shape : marker::triangle)
      {
      case marker::circle:
        cairo_arc (cr, 0, 0, r, 0, 2 * G_PI);
        break;
      case marker::diamond:
        cairo_move_to (cr, 0, -r);
        cairo_line_to (cr, r, 0);
        cairo_line_to (cr, 0, r);
        cairo_line_to (cr, -r, 0);
        break;
      case marker::bar:
        cairo_rectangle (cr, -.2 * r, -r, .4 * r, 2 * r);
        break;
      case marker::triangle:
        cairo_move_to (cr, 0, -r);
        cairo_line_to (cr, .866 * r, .5 * r);
        cairo_line_to (cr, -.866 * r, .5 * r);
        break;
      }
    cairo_close_path (cr);
  }

  void
  paint (const paint_context &ctx, bool precision = false) const
  {
    auto *cr = ctx.cr;
    const double width = std::max (1., ctx.width - 2 * margin);
    const double y
        = precision ? header_height () - gtk_widget_get_height (track) / 2.
                    : ctx.height / 2.;
    const auto [lo, hi] = track_limits ();
    const bool paired = band ();
    const double half = paired ? 9. : 2.25;
    cairo_save (cr);
    cairo_translate (cr, margin, 0);
    if (gradient.empty ())
      cairo_set_source_rgba (cr, 0, 0, 0, .29);
    else
      {
        auto *ramp = cairo_pattern_create_linear (
            width * (bounds.min - lo) / (hi - lo), y,
            width * (bounds.max - lo) / (hi - lo), y);
        for (const auto &[pos, c] : gradient)
          cairo_pattern_add_color_stop_rgba (ramp, pos, c.red, c.green, c.blue,
                                             c.alpha * (paired ? 1 : .4));
        cairo_set_source (cr, ramp);
        cairo_pattern_destroy (ramp);
      }
    cairo_rectangle (cr, 0, y - half, width, 2 * half);
    cairo_fill (cr);
    cairo_set_source_rgba (cr, 1, 1, 1, .25);
    cairo_rectangle (cr, 0, y - 2.25, width * fraction (bounds.soft_min), 4.5);
    cairo_rectangle (cr, width * fraction (bounds.soft_max), y - 2.25,
                     width * (1 - fraction (bounds.soft_max)), 4.5);
    cairo_fill (cr);
    if (!paired && (gradient.empty () || values.size () > 1))
      {
        const auto a = values.size () > 1 ? values.front () : 0.;
        cairo_set_source_rgba (cr, 1, 1, 1, .6);
        cairo_rectangle (cr, width * fraction (a), y - 2.25,
                         width * (fraction (values.back ()) - fraction (a)),
                         4.5);
        cairo_fill (cr);
      }
    if (gtk_widget_is_sensitive (track))
      for (std::size_t i = 0; i < values.size (); ++i)
        {
          cairo_save (cr);
          cairo_translate (cr, width * fraction (values[i]), y);
          if (paired)
            {
              const bool top = upper (i);
              cairo_translate (cr, 0, top ? -7 : 7);
              if (top)
                cairo_scale (cr, 1, -1);
            }
          marker_path (cr, i == selected || paired ? 6 : 4);
          cairo_set_source_rgba (cr, 0, 0, 0, paired ? 1 : .4);
          cairo_set_line_width (cr, 2);
          cairo_stroke_preserve (cr);
          gdk_cairo_set_source_rgba (cr, &ctx.color);
          if (gradient.empty () || (paired && (i == 1 || i == 2)))
            cairo_fill (cr);
          else
            {
              cairo_set_line_width (cr, 1.5);
              cairo_stroke (cr);
            }
          cairo_restore (cr);
        }
    cairo_restore (cr);
  }

  void
  loupe (const paint_context &ctx) const
  {
    if (!editing)
      return;
    const auto [lo, hi] = track_limits ();
    const double width = ctx.width - 2 * margin;
    const double height = ctx.height;
    const double ht = header_height ();
    auto *cr = ctx.cr;
    auto text
        = [&] (const std::string &s, double y, bool right, double limit = 0.)
      {
        gtk::owned<PangoLayout> layout (
            gtk_widget_create_pango_layout (track, s.c_str ()));
        if (limit > 0)
          {
            pango_layout_set_width (layout.get (), int (limit * PANGO_SCALE));
            pango_layout_set_ellipsize (layout.get (), PANGO_ELLIPSIZE_END);
          }
        int w;
        pango_layout_get_pixel_size (layout.get (), &w, nullptr);
        cairo_move_to (cr, margin + (right ? width - w : 0), y);
        pango_cairo_show_layout (cr, layout.get ());
        return w;
      };
    if (circle ())
      {
        cairo_save (cr);
        const auto radius = width * .49;
        cairo_translate (cr, ctx.width * .5, height * .5);
        auto hue_color = [cr] (double turn)
          {
            float r, g, b;
            gtk_hsv_to_rgb (turn, 1, 1, &r, &g, &b);
            cairo_set_source_rgba (cr, r, g, b, .4);
          };
        constexpr double angle = 2 * G_PI / 72;
        for (int i = 0; i < 72; ++i)
          {
            hue_color ((i + .5) / 72);
            cairo_move_to (cr, 0, 0);
            cairo_arc (cr, 0, 0, radius, G_PI_2 + i * angle,
                       G_PI_2 + (i + 1) * angle);
            cairo_fill (cr);
          }
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_arc (cr, 0, 0, radius * .75, 0, 2 * G_PI);
        cairo_fill (cr);
        hue_color (fraction (values[selected]));
        cairo_arc (cr, 0, 0, radius * .5, 0, 2 * G_PI);
        cairo_fill (cr);
        cairo_rotate (cr, fraction (values[selected]) * 2 * G_PI);
        cairo_translate (cr, 0, radius);
        marker_path (cr, 10);
        gdk_cairo_set_source_rgba (cr, &ctx.color);
        cairo_fill (cr);
        cairo_restore (cr);
      }
    else
      {
        const auto scale = 5 * resolution () / (hi - lo);
        const auto line = [&] (double pos)
          {
            cairo_move_to (cr, margin + width * pos, ht * .7);
            const auto end = .5 * (1 + (pos - anchor) / scale);
            for (int j = 0; j <= 64; ++j)
              {
                const double t = j / 64.;
                const auto x = std::lerp (pos, end, t * t);
                cairo_line_to (cr, margin + width * x,
                               std::lerp (ht, height, t));
                if (x < 0 || x > 1)
                  break;
              }
            cairo_stroke (cr);
          };
        cairo_save (cr);
        cairo_rectangle (cr, margin, ht, width, height - ht);
        cairo_clip (cr);
        cairo_set_line_width (cr, .5);
        // fainter guidelines fall below a single alpha level
        const double center = std::round (anchor / scale);
        for (int k = -255; k <= 255; ++k)
          {
            const auto pos = (center + k) * scale;
            if (pos < 0 || pos >= 1)
              continue;
            cairo_set_source_rgba (
                cr, ctx.color.red, ctx.color.green, ctx.color.blue,
                scale / std::max (scale, std::abs (pos - anchor)));
            line (pos);
          }
        cairo_restore (cr);
        cairo_set_line_width (cr, 2);
        line (fraction (values[selected]));
        paint (ctx, true);
        text (format (lo), ht, false);
        text (format (hi), ht, true);
      }
    const auto space = width - 6 - text (format (values[selected]), 0, true);
    if (space > 0)
      text (gtk_label_get_text (title), 0, false, space);
  }
};

using owner = std::shared_ptr<control>;

static owner
_control (GtkWidget *widget)
{
  return *gtk::attached<owner> (widget);
}

static void
_state_changed (GtkWidget *track, GtkStateFlags previous)
{
  // an entire panel can become insensitive while the track's own flag stays
  // set
  if ((previous ^ gtk_widget_get_state_flags (track))
      & GTK_STATE_FLAG_INSENSITIVE)
    gtk_accessible_update_state (GTK_ACCESSIBLE (track),
                                 GTK_ACCESSIBLE_STATE_DISABLED,
                                 !gtk_widget_is_sensitive (track), -1);
  gtk_widget_queue_draw (track);
}

static range_change
_single (change changed)
{
  if (!changed)
    return {};
  return [fn = std::move (changed)] (drag_phase phase, const auto &value)
    { fn (phase, value.front ()); };
}

struct choices
{
  std::vector<int> ids;
  std::function<void (int)> changed;
  std::function<void (std::string_view)> custom;
  guint selected, reset;
  bool deferred = false, extra = false;

  guint
  index (int id) const
  {
    const auto it = std::ranges::find (ids, id);
    if (it == ids.end ())
      throw std::invalid_argument ("unknown choice");
    return it - ids.begin ();
  }
};

static gtk::owned<GtkListItemFactory>
_factory (const char *label, bool popup)
{
  gtk::owned<GtkListItemFactory> factory (gtk_signal_list_item_factory_new ());
  gtk::on (
      factory.get (), "setup",
      [caption = std::string (label)] (GtkListItemFactory *, GtkListItem *item)
        {
          auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
          auto *title = gtk_label_new (caption.c_str ());
          gtk_label_set_xalign (GTK_LABEL (title), 0);
          gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
          gtk_widget_set_hexpand (title, true);
          gtk_box_append (row, title);
          auto *value = gtk_label_new (nullptr);
          gtk_label_set_ellipsize (GTK_LABEL (value), PANGO_ELLIPSIZE_END);
          gtk_label_set_xalign (GTK_LABEL (value), 1);
          gtk_widget_set_hexpand (value, true);
          gtk_box_append (row, value);
          gtk_list_item_set_child (item, GTK_WIDGET (row));
        });
  gtk::on (factory.get (), "bind",
           [popup] (GtkListItemFactory *, GtkListItem *item)
             {
               auto *row = gtk_list_item_get_child (item);
               const auto *text = gtk_string_object_get_string (
                   GTK_STRING_OBJECT (gtk_list_item_get_item (item)));
               auto *title = GTK_LABEL (gtk_widget_get_first_child (row));
               gtk_widget_set_visible (
                   GTK_WIDGET (title),
                   (!popup || !gtk_list_item_get_position (item))
                       && std::string_view (text)
                              != gtk_label_get_text (title));
               gtk_label_set_text (GTK_LABEL (gtk_widget_get_last_child (row)),
                                   text);
             });
  return factory;
}

static GtkWidget *
_child (GtkWidget *drop, GType type)
{
  for (auto *child = gtk_widget_get_first_child (drop); child;
       child = gtk_widget_get_next_sibling (child))
    if (G_TYPE_CHECK_INSTANCE_TYPE (child, type))
      return child;
  g_assert_not_reached ();
}

static GtkEditable *
_search_entry (GtkWidget *widget)
{
  if (GTK_IS_SEARCH_ENTRY (widget))
    return GTK_EDITABLE (widget);
  for (auto *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *entry = _search_entry (child))
      return entry;
  return nullptr;
}

static bool
_search_matches (GtkStringList *model, int position, std::string_view query,
                 bool exact = false)
{
  if (query.empty ())
    return true;
  g_autofree char *name
      = g_utf8_casefold (gtk_string_list_get_string (model, position), -1);
  return exact ? query == name : std::string_view (name).contains (query);
}

static void
_chosen (GtkDropDown *drop)
{
  auto &state = *gtk::attached<choices> (drop);
  guint pos = gtk_drop_down_get_selected (drop);
  if (state.deferred || pos == state.selected
      || pos == GTK_INVALID_LIST_POSITION)
    return;
  state.selected = pos;
  if (state.changed)
    state.changed (state.ids[pos]);
}
}

double
limits::increment (double lo, double hi) const
{
  if (step)
    return step;
  const double order = std::log10 (
      std::min (hi - lo, std::max (std::abs (lo), std::abs (hi))) / 100.);
  const auto power = std::floor (order + .1);
  return std::pow (10., power) * (order - power > .5 ? 5 : 1);
}

bool
limits::accepts (double value) const
{
  return !strict_entry
         || (value >= min && value <= max
             && (digits || std::trunc (value) == value));
}

double
limits::quantize (double value) const
{
  const auto base = std::pow (10., digits);
  return std::round (value * base) / base;
}

static double
_reciprocal_step (const limits &bounds, double lo, double hi)
{
  if (!bounds.zoom_step)
    return bounds.reciprocal_step;
  const double span = 1 / bounds.soft_min - 1 / bounds.soft_max;
  return bounds.reciprocal_step * std::min (1., (1 / lo - 1 / hi) / span);
}

double
limits::stepped (double value, double steps, double lo, double hi,
                 GdkModifierType mods) const
{
  if (!steps)
    return value;
  const bool shift = mods & GDK_SHIFT_MASK, ctrl = mods & GDK_CONTROL_MASK;
  const auto distance = steps * (shift ? 10. : ctrl ? .1 : 1.);
  double delta;
  if (reciprocal_step)
    {
      // a large upward step can cross zero in reciprocal space
      const auto inverse
          = 1 / value - distance * _reciprocal_step (*this, lo, hi);
      delta = 1 / std::max (1 / max, inverse) - value;
    }
  else
    delta = logarithmic ? value * (std::pow (.97, -distance) - 1)
                        : distance * increment (lo, hi);
  auto x
      = quantize (value
                  + std::copysign (std::max (std::abs (delta),
                                             std::pow (10., -double (digits))),
                                   steps));
  if (suffix == "°" && hi - lo == 360 && (x < lo || x > hi))
    x += x < lo ? 360 : -360;
  else if (!(shift && ctrl))
    x = std::clamp (x, lo, hi);
  return std::clamp (x, min, max);
}

GtkWidget *
picker_button (const char *label, std::optional<float> shade)
{
  auto *button
      = icon_button (label,
                     [shade] (const paint_context &ctx)
                       {
                         auto *cr = ctx.cr;
                         if (shade)
                           cairo_set_source_rgb (cr, *shade, *shade, *shade);
                         cairo_scale (cr, ctx.width, ctx.height);
                         cairo_arc (cr, .12, .88, .09, 0, 2 * G_PI);
                         cairo_fill (cr);
                         cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
                         cairo_set_line_width (cr, .13);
                         cairo_move_to (cr, .48, .17);
                         cairo_line_to (cr, .74, .52);
                         cairo_move_to (cr, .12, .70);
                         cairo_line_to (cr, .82, .19);
                         cairo_stroke (cr);
                         cairo_set_line_width (cr, .34);
                         cairo_move_to (cr, .82, .19);
                         cairo_line_to (cr, .65, .32);
                         cairo_stroke (cr);
                       });
  gtk_widget_add_css_class (button, "flat");
  gtk_widget_set_size_request (button, picker_width, -1);
  gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
  return button;
}

GtkWidget *
add_picker (GtkWidget *slider, const char *label)
{
  auto *button = picker_button (label);
  gtk_widget_set_margin_end (gtk_widget_get_first_child (slider), 0);
  gtk_box_append (GTK_BOX (slider), button);
  return button;
}

static void
_check (const limits &bounds)
{
  if (!std::isfinite (bounds.max - bounds.min) || !std::isfinite (bounds.step)
      || !(bounds.min <= bounds.soft_min && bounds.soft_min < bounds.soft_max
           && bounds.soft_max <= bounds.max)
      || bounds.step < 0 || bounds.digits > 20
      || !std::isfinite (bounds.reciprocal_step) || bounds.reciprocal_step < 0
      || (bounds.reciprocal_step
          && (bounds.min <= 0 || bounds.step || bounds.logarithmic)))
    throw std::invalid_argument ("invalid slider limits");
}

GtkWidget *
range (const char *label, limits bounds, std::vector<double> reset,
       std::vector<double> values, range_change changed,
       std::vector<stop> gradient)
{
  _check (bounds);
  auto state = std::make_shared<control> ();
  state->bounds = bounds;
  state->reset = std::move (reset);
  state->values = std::move (values);
  state->gradient = std::move (gradient);
  state->changed = std::make_shared<const range_change> (std::move (changed));
  state->check (state->reset);
  state->check (state->values);

  auto *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append (GTK_BOX (box), body);
  // align the tracks of rows with and without a picker
  gtk_widget_set_margin_end (body, picker_width);
  gtk_widget_add_css_class (box, "bauhaus-slider");
  gtk::attach<owner> (box, state);

  state->minimum = bounds.soft_min;
  state->maximum = bounds.soft_max;
  auto *header = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  state->title = GTK_LABEL (gtk_label_new (label));
  gtk_label_set_xalign (state->title, 0);
  gtk_label_set_ellipsize (state->title, PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (GTK_WIDGET (state->title), true);
  state->value = GTK_LABEL (gtk_label_new (nullptr));
  gtk_widget_set_margin_start (header, int (margin));
  gtk_widget_set_margin_end (header, int (margin));
  gtk_box_append (GTK_BOX (header), GTK_WIDGET (state->title));
  gtk_box_append (GTK_BOX (header), GTK_WIDGET (state->value));
  gtk_box_append (GTK_BOX (body), header);
  state->track = drawing_area (
      label, 32, 14, [state] (const paint_context &ctx)
        { state->paint (ctx); }, GTK_ACCESSIBLE_ROLE_SLIDER);
  gtk_widget_add_css_class (state->track, "bauhaus-track");
  gtk_widget_set_focusable (state->track, true);
  gtk_widget_set_hexpand (state->track, true);
  gtk::on (state->track, "state-flags-changed", _state_changed);
  gtk_box_append (GTK_BOX (body), state->track);
  gtk_widget_set_has_tooltip (box, true);
  gtk::on (
      box, "query-tooltip",
      [state] (GtkWidget *self, int x, int y, bool keyboard, GtkTooltip *tip)
        {
          return tooltips_enabled (self)
                 && state->tooltip (self, x, y, keyboard, tip);
        });

  state->popup = GTK_POPOVER (gtk_popover_new ());
  gtk_popover_set_has_arrow (state->popup, false);
  gtk_widget_add_css_class (GTK_WIDGET (state->popup), "bauhaus-precision");
  auto *overlay = GTK_OVERLAY (gtk_overlay_new ());
  state->canvas
      = drawing_area (nullptr, 0, 0, [state] (const paint_context &ctx)
                        { state->loupe (ctx); });
  gtk_overlay_set_child (overlay, state->canvas);
  state->spin = GTK_SPIN_BUTTON (
      gtk_spin_button_new_with_range (bounds.min, bounds.max, state->step ()));
  gtk_spin_button_set_digits (state->spin, bounds.digits);
  gtk_spin_button_set_numeric (state->spin, false);
  gtk_spin_button_set_update_policy (state->spin, GTK_UPDATE_IF_VALID);
  gtk_accessible_update_property (GTK_ACCESSIBLE (state->spin),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  auto *spin = GTK_WIDGET (state->spin);
  gtk_widget_set_valign (spin, GTK_ALIGN_CENTER);
  gtk_widget_set_can_target (spin, false);
  gtk_editable_set_alignment (GTK_EDITABLE (spin), 1);
  gtk_editable_set_width_chars (GTK_EDITABLE (spin), 1);
  gtk_text_set_max_length (
      GTK_TEXT (gtk_editable_get_delegate (GTK_EDITABLE (spin))), 128);
  gtk_overlay_add_overlay (overlay, spin);
  gtk_popover_set_child (state->popup, GTK_WIDGET (overlay));
  gtk_box_append (GTK_BOX (body), GTK_WIDGET (state->popup));
  state->refresh ();

  gtk::on (box, "unmap", [] (GtkWidget *self) { _control (self)->detach (); });
  gtk::on (state->track, "notify::has-focus",
           [state]
             {
               if (!gtk_widget_has_focus (state->track))
                 state->complete_click ();
             });
  gtk::on (state->popup, "closed", [state] { state->close (false); });
  gtk::on (state->spin, "output",
           [weak = std::weak_ptr (state)]
             {
               auto s = weak.lock ();
               return s && s->editing;
             });
  gtk::on (state->spin, "value-changed",
           [weak = std::weak_ptr (state)] (GtkSpinButton *spin)
             {
               if (const auto s = weak.lock ();
                   s && !s->syncing && !s->editing)
                 {
                   const auto value = gtk_spin_button_get_value (spin);
                   if (s->bounds.accepts (value))
                     s->commit (s->adjusted (value));
                   else
                     s->refresh ();
                 }
             });
  bind_input (GTK_WIDGET (state->popup),
              { .key = [state] (guint key, GdkModifierType mods)
                  { return state->key (key, mods); },
                .capture = true });
  bind_input (
      state->canvas,
      { .drag =
            [state] (drag_phase phase, pointer_sample sample)
          {
            if (phase != drag_phase::cancel)
              state->preview (sample);
            if (phase == drag_phase::end || phase == drag_phase::cancel)
              state->close (phase == drag_phase::end);
          },
        .motion = [state] (pointer_sample sample) { state->preview (sample); },
        .secondary = [state] (pointer_sample) { state->close (false); },
        .scroll =
            [state] (pointer_sample, double, double dy)
          {
            if (dy)
              state->zoom (dy);
            return true;
          },
        .middle = [state] (pointer_sample) { state->zoom (0); },
        .discrete = true,
        .motion_on_enter = false });
  for (auto *part : { header, state->track })
    bind_input (
        part,
        { .drag = [state, upper = part == header] (drag_phase phase,
                                                   pointer_sample point)
            { state->drag (phase, point, upper); },
          .secondary =
              [state] (pointer_sample point)
            {
              if (state->band ())
                state->select (point);
              state->open ();
            },
          .scroll =
              [state] (pointer_sample p, double dx, double dy)
            {
              gtk_widget_grab_focus (state->track);
              state->complete_click ();
              if (state->band ())
                state->select (p);
              state->adjust (std::abs (dx) > std::abs (dy) ? dx : -dy,
                             p.modifiers);
              return true;
            },
          .key = [state] (guint key, GdkModifierType mods)
            { return state->key (key, mods); },
          .double_click =
              [box, state] (pointer_sample p)
            {
              const auto hold = gtk::hold (box);
              const auto binding = state->changed;
              state->finish (drag_phase::cancel);
              if (state->changed == binding && gtk_widget_get_mapped (box))
                _reset (box, p.modifiers);
            },
          .middle = [state] (pointer_sample) { state->zoom (0); },
          .discrete = true });
  return box;
}

GtkWidget *
slider (const char *label, limits bounds, double value, change changed,
        std::vector<stop> gradient)
{
  return range (label, bounds, { bounds.reset }, { value },
                _single (std::move (changed)), std::move (gradient));
}

void
set_range (GtkWidget *widget, std::vector<double> values)
{
  auto state = _control (widget);
  state->check (values);
  state->values = std::move (values);
  state->refresh ();
}

void
set_label (GtkWidget *widget, const char *label)
{
  auto state = _control (widget);
  gtk_label_set_text (state->title, label);
  for (auto *control : { state->track, GTK_WIDGET (state->spin) })
    gtk_accessible_update_property (GTK_ACCESSIBLE (control),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk_widget_queue_draw (state->canvas);
}

void
set_value (GtkWidget *widget, double value)
{
  set_range (widget, { value });
}

void
set_value (GtkWidget *widget, double value, const limits &bounds)
{
  auto state = _control (widget);
  if (state->bounds != bounds)
    {
      _check (bounds);
      state->bounds = bounds;
      state->check ({ bounds.reset });
      state->reset.front () = bounds.reset;
      state->minimum = bounds.soft_min;
      state->maximum = bounds.soft_max;
      gtk_spin_button_set_digits (state->spin, bounds.digits);
    }
  set_value (widget, value);
}

double
value (GtkWidget *widget)
{
  const auto state = _control (widget);
  return state->values[state->selected];
}

std::string
value_text (GtkWidget *widget)
{
  return gtk_label_get_text (_control (widget)->value);
}

GtkWidget *
track (GtkWidget *widget)
{
  return _control (widget)->track;
}
GtkSpinButton *
entry (GtkWidget *widget)
{
  return _control (widget)->spin;
}

void
set_range_change (GtkWidget *widget, range_change changed)
{
  auto state = _control (widget);
  if (state->initial.empty ())
    state->refresh ();
  else
    state->detach ();
  gtk::detach<std::function<bool ()>> (widget);
  state->changed = std::make_shared<const range_change> (std::move (changed));
}

void
open_editor (GtkWidget *widget)
{
  _control (widget)->open ();
}

limits
visible_limits (GtkWidget *widget)
{
  const auto state = _control (widget);
  auto result = state->bounds;
  const auto [lo, hi] = state->track_limits ();
  if (result.reciprocal_step)
    result.reciprocal_step = _reciprocal_step (result, lo, hi);
  result.soft_min = lo;
  result.soft_max = hi;
  return result;
}

bool
is_slider (GtkWidget *widget)
{
  return gtk::attached<owner> (widget);
}

void
reset_zoom (GtkWidget *widget)
{
  auto state = _control (widget);
  state->reset_zoom ();
  state->refresh ();
}

bool
changed (GtkWidget *widget)
{
  if (const auto menu = offered (widget))
    return !menu->ids.empty () && menu->selected != menu->reset;
  const auto state = _control (widget);
  // the tab marker uses the distance on the track (bauhaus.c:1458-1466)
  return !std::ranges::equal (state->values, state->reset,
                              [&] (double a, double b)
                                {
                                  if (state->bounds.logarithmic)
                                    return std::abs (state->fraction (a)
                                                     - state->fraction (b))
                                           <= .001;
                                  // a zoomed track may exclude its default
                                  const auto [lo, hi] = state->track_limits ();
                                  return std::abs (a - b) <= .001 * (hi - lo);
                                });
}

void
set_change (GtkWidget *widget, change changed)
{
  set_range_change (widget, _single (std::move (changed)));
}

void
set_gradient (GtkWidget *widget, std::vector<stop> gradient)
{
  auto state = _control (widget);
  state->gradient = std::move (gradient);
  gtk_widget_queue_draw (state->track);
}

void
set_hue_gradient (GtkWidget *widget)
{
  set_gradient (widget, { { 0, { 1, 0, 0, 1 } },
                          { .166, { 1, 1, 0, 1 } },
                          { .322, { 0, 1, 0, 1 } },
                          { .498, { 0, 1, 1, 1 } },
                          { .664, { 0, 0, 1, 1 } },
                          { .830, { 1, 0, 1, 1 } },
                          { 1, { 1, 0, 0, 1 } } });
}

void
set_marker (GtkWindow *window, marker shape)
{
  gtk::attach<marker> (window, shape);
  auto invalidate = [] (this auto &self, GtkWidget *widget) -> void
    {
      if (auto *s = gtk::attached<owner> (widget))
        {
          gtk_widget_queue_draw ((*s)->track);
          if ((*s)->editing)
            gtk_widget_queue_draw ((*s)->canvas);
        }
      else
        for (auto *child = gtk_widget_get_first_child (widget); child;
             child = gtk_widget_get_next_sibling (child))
          self (child);
    };
  invalidate (GTK_WIDGET (window));
}

void
set_preset (GtkWidget *widget, std::function<bool ()> apply)
{
  gtk::attach<std::function<bool ()>> (widget, std::move (apply));
}

void
reset (GtkWidget *widget)
{
  if (GTK_IS_DROP_DOWN (widget))
    gtk_drop_down_set_selected (GTK_DROP_DOWN (widget),
                                gtk::attached<choices> (widget)->reset);
  else
    _control (widget)->restore ();
}

int
selection::stepped (double steps) const
{
  const auto position = std::clamp (selected + std::round (steps), 0.,
                                    double (ids.size () - 1));
  return ids[std::size_t (position)];
}

std::optional<selection>
offered (GtkWidget *widget)
{
  if (const auto *state = gtk::attached<choices> (widget))
    return selection{ state->ids,
                      gtk_drop_down_get_selected (GTK_DROP_DOWN (widget)),
                      state->reset };
  return {};
}

void
open_chooser (GtkWidget *widget)
{
  auto *popup = GTK_POPOVER (_child (widget, GTK_TYPE_POPOVER));
  if (gtk_widget_get_mapped (GTK_WIDGET (popup)))
    return;
  gtk_widget_grab_focus (widget);
  gtk_popover_set_offset (popup, 0, -gtk_widget_get_height (widget));
  gtk_popover_popup (popup);
}

bool
choose_text (GtkWidget *widget, std::string_view text)
{
  auto &state = *gtk::attached<choices> (widget);
  auto *drop = GTK_DROP_DOWN (widget);
  auto *strings = GTK_STRING_LIST (gtk_drop_down_get_model (drop));
  g_autofree char *query = g_utf8_casefold (text.data (), text.size ());
  const int count = int (state.ids.size ()) - state.extra;
  int found = -1;
  for (int i = 0; i < count; ++i)
    // an editable chooser must accept "1:1" even if "1.91:1" is its only
    // substring match (568e41788a src/bauhaus/bauhaus.c:2835-2838)
    if (_search_matches (strings, i, query, bool (state.custom)))
      {
        if (found >= 0)
          {
            found = -1;
            break;
          }
        found = i;
      }
  if (found >= 0)
    gtk_drop_down_set_selected (drop, found);
  else if (state.custom)
    state.custom (text);
  else
    return false;
  return true;
}

void
set_choices (GtkWidget *widget, const std::vector<option> &options,
             int selected, std::optional<int> reset)
{
  auto &state = *gtk::attached<choices> (widget);
  auto *drop = GTK_DROP_DOWN (widget);
  auto *strings = GTK_STRING_LIST (gtk_drop_down_get_model (drop));
  std::vector<const char *> labels;
  state.ids.clear ();
  for (const auto &item : options)
    {
      state.ids.push_back (item.id);
      labels.push_back (item.label.c_str ());
    }
  labels.push_back (nullptr);
  state.extra = false;
  state.selected = state.index (selected);
  state.reset = state.index (reset.value_or (selected));
  g_object_freeze_notify (G_OBJECT (drop));
  gtk_string_list_splice (strings, 0,
                          g_list_model_get_n_items (G_LIST_MODEL (strings)),
                          labels.data ());
  gtk_drop_down_set_selected (drop, state.selected);
  gtk_drop_down_set_enable_search (drop,
                                   options.size () > 8 || bool (state.custom));
  g_object_thaw_notify (G_OBJECT (drop));
}

GtkWidget *
chooser (const char *label, const std::vector<option> &options, int selected,
         std::function<void (int)> changed, std::optional<int> reset,
         std::function<void (std::string_view)> custom)
{
  auto *strings = gtk_string_list_new (nullptr);
  auto *drop = gtk_drop_down_new (G_LIST_MODEL (strings), nullptr);
  auto &state = gtk::attach<choices> (drop);
  state.changed = std::move (changed);
  state.custom = std::move (custom);
  set_choices (drop, options, selected, reset);
  gtk_widget_add_css_class (drop, "bauhaus-chooser");
  gtk_accessible_update_property (GTK_ACCESSIBLE (drop),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk::on (drop, "notify::selected", _chosen);
  auto *dropdown = GTK_DROP_DOWN (drop);
  gtk_drop_down_set_search_match_mode (dropdown,
                                       GTK_STRING_FILTER_MATCH_MODE_SUBSTRING);
  gtk_drop_down_set_list_factory (dropdown, _factory (label, true).get ());
  gtk_drop_down_set_factory (dropdown, _factory (label, false).get ());
  // GtkDropDown documents the button and popover as its CSS children
  auto *button = _child (drop, GTK_TYPE_BUTTON);
  auto *menu = _child (drop, GTK_TYPE_POPOVER);
  auto *popup = GTK_POPOVER (menu);
  auto *search = _search_entry (menu);
  const auto query = [search]
    {
      return search && gtk_widget_get_mapped (GTK_WIDGET (search))
                 ? gtk_editable_get_text (search)
                 : "";
    };
  const auto count = [strings]
    { return int (g_list_model_get_n_items (G_LIST_MODEL (strings))); };
  auto move = [dropdown, strings, query, count] (int steps)
    {
      g_autofree char *match = g_utf8_casefold (query (), -1);
      int index = int (gtk_drop_down_get_selected (dropdown));
      const int direction = steps > 0 ? 1 : -1;
      const auto size = count ();
      for (int i = index + direction; steps && i >= 0 && i < size;
           i += direction)
        if (_search_matches (strings, i, match))
          {
            index = i;
            steps -= direction;
          }
      gtk_drop_down_set_selected (dropdown, index);
      return true;
    };
  const auto arrow_step = [] (guint key)
    {
      switch (key)
        {
        case GDK_KEY_Left:
        case GDK_KEY_KP_Left:
        case GDK_KEY_Up:
        case GDK_KEY_KP_Up:
          return -1;
        case GDK_KEY_Right:
        case GDK_KEY_KP_Right:
        case GDK_KEY_Down:
        case GDK_KEY_KP_Down:
          return 1;
        default:
          return 0;
        }
    };
  gtk_widget_set_focus_on_click (button, false);
  gtk_popover_set_has_arrow (popup, false);
  // a second press at the opening position belongs to the control.
  // a quick press on another row must reach the native list
  struct opening
  {
    gint64 until = 0;
    int distance = 0;
    double x = 0, y = 0;
  };
  auto &click = gtk::attach<opening> (menu);
  auto &navigated = gtk::attach<bool> (menu);
  gtk::on (menu, "closed",
           [&click, &navigated]
             {
               click = {};
               navigated = false;
             });
  bind_input (
      menu,
      { .scroll =
            [move, &navigated] (pointer_sample, double dx, double dy)
          {
            const int steps = int (std::abs (dx) > std::abs (dy) ? dx : dy);
            navigated |= steps != 0;
            return move (steps);
          },
        .key =
            [=, &navigated] (guint key, GdkModifierType mods)
          {
            if (key == GDK_KEY_Escape)
              {
                gtk_popover_popdown (popup);
                return true;
              }
            if (mods)
              return false;
            switch (key)
              {
              case GDK_KEY_Home:
              case GDK_KEY_KP_Home:
                navigated = true;
                return move (-count ());
              case GDK_KEY_End:
              case GDK_KEY_KP_End:
                navigated = true;
                return move (count ());
              case GDK_KEY_Return:
              case GDK_KEY_KP_Enter:
                {
                  auto *focus
                      = gtk_root_get_focus (gtk_widget_get_root (drop));
                  if (!navigated && !GTK_IS_EDITABLE (focus))
                    return false;
                  auto target = gtk::hold (drop);
                  if (!navigated && *query () && !choose_text (drop, query ()))
                    return true;
                  gtk_popover_popdown (popup);
                  return true;
                }
              default:
                if (const int step = arrow_step (key))
                  {
                    navigated = true;
                    return move (step);
                  }
                return false;
              }
          },
        .capture = true,
        .discrete = true,
        .press =
            [weak = gtk::weak (drop), popup, &click] (pointer_sample p)
          {
            if (g_get_monotonic_time () > click.until || !weak)
              return false;
            auto *from = gtk_widget_get_native (weak.get ());
            auto *to = GTK_NATIVE (popup);
            double x = click.x, y = click.y, dx, dy;
            if (!gdk_surface_translate_coordinates (
                    gtk_native_get_surface (from), gtk_native_get_surface (to),
                    &x, &y))
              return false;
            gtk_native_get_surface_transform (to, &dx, &dy);
            if (std::abs (x - (p.x + dx)) > click.distance
                || std::abs (y - (p.y + dy)) > click.distance)
              return false;
            auto target = gtk::hold (weak.get ());
            gtk_popover_popdown (popup);
            _reset (target.get (), p.modifiers);
            return true;
          } });
  auto show = [drop, button, &click] (const pointer_sample *point)
    {
      click = {};
      if (point)
        {
          auto *from = gtk_widget_get_native (drop);
          const graphene_point_t local{ float (point->x), float (point->y) };
          graphene_point_t origin;
          if (gtk_widget_compute_point (button, GTK_WIDGET (from), &local,
                                        &origin))
            {
              gtk_native_get_surface_transform (from, &click.x, &click.y);
              click.x += origin.x;
              click.y += origin.y;
              click.until
                  = g_get_monotonic_time () + _click_time (drop) * 1000;
              g_object_get (gtk_widget_get_settings (drop),
                            "gtk-double-click-distance", &click.distance,
                            nullptr);
            }
        }
      open_chooser (drop);
    };
  bind_input (button,
              { .drag =
                    [show] (drag_phase phase, pointer_sample p)
                  {
                    if (phase == drag_phase::begin)
                      show (&p);
                  },
                .secondary = [show] (pointer_sample) { show (nullptr); },
                .scroll =
                    [move, drop] (pointer_sample, double dx, double dy)
                  {
                    gtk_widget_grab_focus (drop);
                    return move (
                        int (std::abs (dx) > std::abs (dy) ? dx : dy));
                  },
                .key =
                    [arrow_step, move] (guint key, GdkModifierType mods)
                  {
                    const int step = arrow_step (key);
                    return !mods && step && move (step);
                  },
                .double_click =
                    [drop, popup] (pointer_sample p)
                  {
                    gtk_popover_popdown (popup);
                    _reset (drop, p.modifiers);
                  },
                .capture = true,
                .discrete = true });
  return drop;
}

void
mute_scrolling (GtkWidget *widget)
{
  auto *popup = _child (widget, GTK_TYPE_POPOVER);
  auto weak = gtk::weak (widget);
  gtk::on (popup, "map",
           [weak]
             {
               if (weak)
                 gtk::attached<choices> (weak.get ())->deferred = true;
             });
  gtk::on (popup, "closed",
           [weak]
             {
               if (weak)
                 {
                   gtk::attached<choices> (weak.get ())->deferred = false;
                   _chosen (GTK_DROP_DOWN (weak.get ()));
                 }
             });
}

void
append_choice (GtkWidget *widget, const option &item)
{
  auto &state = *gtk::attached<choices> (widget);
  const auto position = state.ids.size () - state.extra;
  state.ids.insert (state.ids.begin () + position, item.id);
  if (state.selected == position)
    ++state.selected;
  auto *drop = GTK_DROP_DOWN (widget);
  const std::array<const char *, 2> labels{ item.label.c_str () };
  gtk_string_list_splice (GTK_STRING_LIST (gtk_drop_down_get_model (drop)),
                          position, 0, labels.data ());
  gtk_drop_down_set_enable_search (drop, state.ids.size () > 8
                                             || bool (state.custom));
}

void
set_choice (GtkWidget *widget, int selected)
{
  auto &state = *gtk::attached<choices> (widget);
  state.selected = state.index (selected);
  auto *drop = GTK_DROP_DOWN (widget);
  gtk_drop_down_set_selected (drop, state.selected);
  if (state.extra && selected != state.ids.back ())
    {
      state.extra = false;
      state.ids.pop_back ();
      gtk_string_list_remove (GTK_STRING_LIST (gtk_drop_down_get_model (drop)),
                              state.ids.size ());
    }
}

void
set_custom_choice (GtkWidget *widget, const option &value)
{
  auto &state = *gtk::attached<choices> (widget);
  if (!state.extra)
    {
      append_choice (widget, value);
      state.extra = true;
    }
  else
    {
      auto *strings
          = GTK_STRING_LIST (gtk_drop_down_get_model (GTK_DROP_DOWN (widget)));
      const auto index = state.ids.size () - 1;
      state.ids.back () = value.id;
      if (value.label != gtk_string_list_get_string (strings, index))
        {
          const std::array<const char *, 2> labels{ value.label.c_str () };
          gtk_string_list_splice (strings, index, 1, labels.data ());
        }
    }
  set_choice (widget, value.id);
}
}
