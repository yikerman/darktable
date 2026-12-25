/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/bauhaus/controls.h"
#include "ui/dtgtk/paint.hpp"

#include <algorithm>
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
constexpr char slider_key[] = "dt-bauhaus-slider";
constexpr char chooser_key[] = "dt-bauhaus-chooser";

struct control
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

  std::pair<double, double>
  track_limits () const
  {
    // numeric entry can extend the track, but a drag must keep its
    // original coordinate system until release, including on refresh
    const auto &v = initial.empty () ? values : initial;
    return { std::min (bounds.soft_min, v.front ()),
             std::max (bounds.soft_max, v.back ()) };
  }

  double
  fraction (double value) const
  {
    const auto [lo, hi] = track_limits ();
    return std::clamp ((value - lo) / (hi - lo), 0., 1.);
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
    gtk_spin_button_set_range (spin, lo, hi);
    gtk_spin_button_set_value (spin, values[selected]);
    syncing = false;
    gtk_accessible_update_property (
        GTK_ACCESSIBLE (track), GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, lo,
        GTK_ACCESSIBLE_PROPERTY_VALUE_MAX, hi,
        GTK_ACCESSIBLE_PROPERTY_VALUE_NOW, values[selected], -1);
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
  drag (drag_phase phase, pointer_sample sample)
  {
    const double width
        = std::max (1., gtk_widget_get_width (track) - 2 * margin);
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (track);
        start_x = sample.x;
        const auto distance = [&] (double v)
          { return std::abs (margin + fraction (v) * width - start_x); };
        selected = std::ranges::min_element (values, {}, distance)
                   - values.begin ();
        refresh ();
        begin ();
      }
    if (initial.empty ())
      return;
    if (phase != drag_phase::cancel)
      {
        const auto [lo, hi] = track_limits ();
        const double span = hi - lo;
        const double x = sample.modifiers & GDK_CONTROL_MASK
                             ? initial[selected]
                                   + (sample.x - start_x) * span / (width * 10)
                             : lo + (sample.x - margin) * span / width;
        const double scale = std::pow (10., bounds.digits);
        update (
            adjusted (std::clamp (std::round (x * scale) / scale, lo, hi)));
      }
    if (phase == drag_phase::end || phase == drag_phase::cancel)
      finish (phase);
  }

  bool
  key (guint key, GdkModifierType mods)
  {
    if (!initial.empty ())
      return false;
    double step = bounds.step;
    if (mods & GDK_CONTROL_MASK)
      step /= 10;
    if (mods & GDK_SHIFT_MASK)
      step *= 10;
    switch (key)
      {
      case GDK_KEY_Right:
      case GDK_KEY_Up:
        commit (adjusted (values[selected] + step));
        break;
      case GDK_KEY_Left:
      case GDK_KEY_Down:
        commit (adjusted (values[selected] - step));
        break;
      case GDK_KEY_Home:
        commit (adjusted (bounds.min));
        break;
      case GDK_KEY_End:
        commit (adjusted (bounds.max));
        break;
      case GDK_KEY_Page_Up:
        selected = (selected + 1) % values.size ();
        refresh ();
        break;
      case GDK_KEY_Page_Down:
        selected = (selected + values.size () - 1) % values.size ();
        refresh ();
        break;
      case GDK_KEY_BackSpace:
        commit (reset);
        break;
      case GDK_KEY_Return:
      case GDK_KEY_KP_Enter:
        gtk_widget_grab_focus (GTK_WIDGET (spin));
        break;
      default:
        return false;
      }
    return true;
  }

  void
  paint (const paint_context &ctx) const
  {
    auto *cr = ctx.cr;
    const double width = std::max (1., ctx.width - 2 * margin);
    const double y = ctx.height / 2.;
    if (gradient.empty ())
      {
        auto color = ctx.color;
        color.alpha *= .28f;
        gdk_cairo_set_source_rgba (cr, &color);
      }
    else
      {
        auto *ramp
            = cairo_pattern_create_linear (margin, y, width + margin, y);
        for (const auto &[pos, c] : gradient)
          cairo_pattern_add_color_stop_rgba (ramp, pos, c.red, c.green, c.blue,
                                             c.alpha);
        cairo_set_source (cr, ramp);
        cairo_pattern_destroy (ramp);
      }
    cairo_rectangle (cr, margin, y - 3, width, 6);
    cairo_fill (cr);

    gdk_cairo_set_source_rgba (cr, &ctx.color);
    if (gradient.empty ())
      {
        const auto a = values.size () > 1 ? values.front () : reset.front ();
        cairo_rectangle (cr, margin + width * fraction (a), y - 1,
                         width * (fraction (values.back ()) - fraction (a)),
                         2);
        cairo_fill (cr);
      }
    for (std::size_t i = 0; i < values.size (); ++i)
      {
        cairo_arc (cr, margin + fraction (values[i]) * width, y,
                   i == selected ? 5 : 3, 0, 2 * G_PI);
        cairo_fill_preserve (cr);
        cairo_save (cr);
        cairo_set_source_rgba (cr, 0, 0, 0, .5);
        cairo_set_line_width (cr, 1);
        cairo_stroke (cr);
        cairo_restore (cr);
      }
    if (gtk_widget_has_visible_focus (track))
      {
        cairo_rectangle (cr, 1, 1, ctx.width - 2, ctx.height - 2);
        cairo_stroke (cr);
      }
  }
};

using owner = std::shared_ptr<control>;

static owner
_control (GtkWidget *widget)
{
  return *static_cast<owner *> (
      g_object_get_data (G_OBJECT (widget), slider_key));
}

// the panel can close inside the final update, after GTK has ended its drag
static void
_unmap (GtkWidget *widget, gpointer)
{
  _control (widget)->finish (drag_phase::cancel);
}

static void
_state_changed (GtkWidget *track, GtkStateFlags previous, gpointer)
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

static void
_spin (GtkSpinButton *spin, GtkWidget *widget)
{
  auto state = _control (widget);
  if (!state->syncing)
    state->commit (state->adjusted (gtk_spin_button_get_value (spin)));
}

static gboolean
_entry_key (GtkEventControllerKey *, guint key, guint, GdkModifierType,
            GtkWidget *widget)
{
  if (key != GDK_KEY_Escape)
    return false;
  auto state = _control (widget);
  state->refresh ();
  gtk_widget_grab_focus (state->track);
  return true;
}

static void
_reset (GtkButton *, GtkWidget *widget)
{
  auto state = _control (widget);
  state->commit (state->reset);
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
  guint selected;

  guint
  index (int id) const
  {
    const auto it = std::ranges::find (ids, id);
    if (it == ids.end ())
      throw std::invalid_argument ("unknown choice");
    return it - ids.begin ();
  }
};

static void
_chosen (GtkDropDown *drop, GParamSpec *, gpointer data)
{
  auto &state = *static_cast<choices *> (data);
  guint pos = gtk_drop_down_get_selected (drop);
  if (pos == state.selected || pos == GTK_INVALID_LIST_POSITION)
    return;
  state.selected = pos;
  if (state.changed)
    state.changed (state.ids[pos]);
}
}

GtkWidget *
range (const char *label, limits bounds, std::vector<double> reset,
       std::vector<double> values, range_change changed,
       std::vector<stop> gradient)
{
  if (!std::isfinite (bounds.max - bounds.min) || !std::isfinite (bounds.step)
      || !(bounds.min <= bounds.soft_min && bounds.soft_min < bounds.soft_max
           && bounds.soft_max <= bounds.max)
      || !(bounds.step > 0) || bounds.digits > 20)
    throw std::invalid_argument ("invalid slider limits");
  auto state = std::make_shared<control> ();
  state->bounds = bounds;
  state->reset = std::move (reset);
  state->values = std::move (values);
  state->gradient = std::move (gradient);
  state->changed = std::make_shared<const range_change> (std::move (changed));
  state->check (state->reset);
  state->check (state->values);

  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class (box, "bauhaus-slider");
  g_object_set_data_full (G_OBJECT (box), slider_key, new owner (state),
                          [] (gpointer data)
                            { delete static_cast<owner *> (data); });

  auto *header = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  auto *title = GTK_LABEL (gtk_label_new (label));
  gtk_label_set_xalign (title, 0);
  gtk_label_set_ellipsize (title, PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (GTK_WIDGET (title), true);
  gtk_box_append (header, GTK_WIDGET (title));
  state->spin = GTK_SPIN_BUTTON (
      gtk_spin_button_new_with_range (bounds.min, bounds.max, bounds.step));
  gtk_spin_button_set_digits (state->spin, bounds.digits);
  gtk_spin_button_set_update_policy (state->spin, GTK_UPDATE_IF_VALID);
  gtk_accessible_update_property (GTK_ACCESSIBLE (state->spin),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk_box_append (header, GTK_WIDGET (state->spin));
  auto *button
      = icon_button (_ ("reset"),
                     [] (const paint_context &ctx)
                       {
                         cairo_t *cr = ctx.cr;
                         cairo_set_line_width (cr, 1.6);
                         cairo_arc_negative (cr, 8, 8, 5, 0, -1.7 * G_PI);
                         cairo_stroke (cr);
                         cairo_move_to (cr, 14, 8);
                         cairo_line_to (cr, 13, 13);
                         cairo_line_to (cr, 8, 12);
                         cairo_stroke (cr);
                       });
  gtk_widget_add_css_class (button, "flat");
  gtk_box_append (header, button);
  gtk_box_append (GTK_BOX (box), GTK_WIDGET (header));

  // GTK tab traversal enters a box's children but skips the box itself
  state->track = drawing_area (
      label, 32, 20, [state] (const paint_context &ctx)
        { state->paint (ctx); }, GTK_ACCESSIBLE_ROLE_SLIDER);
  gtk_widget_add_css_class (state->track, "bauhaus-track");
  gtk_widget_set_focusable (state->track, true);
  gtk_widget_set_hexpand (state->track, true);
  g_signal_connect (state->track, "state-flags-changed",
                    G_CALLBACK (_state_changed), nullptr);
  gtk_box_append (GTK_BOX (box), state->track);
  state->refresh ();

  g_signal_connect (box, "unmap", G_CALLBACK (_unmap), nullptr);
  auto *keys = gtk_event_controller_key_new ();
  g_signal_connect_object (keys, "key-pressed", G_CALLBACK (_entry_key), box,
                           G_CONNECT_DEFAULT);
  gtk_widget_add_controller (GTK_WIDGET (state->spin), keys);
  g_signal_connect_object (state->spin, "value-changed", G_CALLBACK (_spin),
                           box, G_CONNECT_DEFAULT);
  g_signal_connect_object (button, "clicked", G_CALLBACK (_reset), box,
                           G_CONNECT_DEFAULT);
  bind_input (state->track,
              { .drag = [state] (drag_phase phase, pointer_sample point)
                  { state->drag (phase, point); },
                .secondary = [state] (pointer_sample)
                  { gtk_widget_grab_focus (GTK_WIDGET (state->spin)); },
                .scroll =
                    [state] (pointer_sample p, double dx, double dy)
                  {
                    const double delta = dy ? -dy : dx;
                    return delta
                           && state->key (delta > 0 ? GDK_KEY_Up
                                                    : GDK_KEY_Down,
                                          p.modifiers);
                  },
                .key = [state] (guint key, GdkModifierType mods)
                  { return state->key (key, mods); } });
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
set_value (GtkWidget *widget, double value)
{
  set_range (widget, { value });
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
    state->finish (drag_phase::cancel);
  state->changed = std::make_shared<const range_change> (std::move (changed));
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

GtkWidget *
chooser (const char *label, const std::vector<option> &options, int selected,
         std::function<void (int)> changed)
{
  auto state = std::make_unique<choices> ();
  for (const auto &item : options)
    state->ids.push_back (item.id);
  state->selected = state->index (selected);
  state->changed = std::move (changed);
  auto *strings = gtk_string_list_new (nullptr);
  for (const auto &item : options)
    gtk_string_list_append (strings, item.label.c_str ());
  auto *drop = gtk_drop_down_new (G_LIST_MODEL (strings), nullptr);
  gtk_widget_add_css_class (drop, "bauhaus-chooser");
  gtk_accessible_update_property (GTK_ACCESSIBLE (drop),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (drop), state->selected);
  g_signal_connect (drop, "notify::selected", G_CALLBACK (_chosen),
                    state.get ());
  g_object_set_data_full (G_OBJECT (drop), chooser_key, state.release (),
                          [] (gpointer data)
                            { delete static_cast<choices *> (data); });
  return drop;
}

void
set_choice (GtkWidget *widget, int selected)
{
  auto &state = *static_cast<choices *> (
      g_object_get_data (G_OBJECT (widget), chooser_key));
  state.selected = state.index (selected);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (widget), state.selected);
}
}
