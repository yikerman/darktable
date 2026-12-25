/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/settings.h"
#include "ops/retouch/tool.h"
#include "runtime/point.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/masks/outline.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
namespace
{
constexpr const char *algorithm_names[]{ N_ ("clone"), N_ ("heal"),
                                         N_ ("blur"), N_ ("fill") };
constexpr const char *drawing_names[]{ N_ ("circle"), N_ ("ellipse"),
                                       N_ ("path"), N_ ("brush") };

GtkWidget *
_row (GtkWidget *box)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_box_set_homogeneous (GTK_BOX (row), true);
  gtk_box_append (GTK_BOX (box), row);
  return row;
}

bool
_control_held (GtkWidget *widget)
{
  auto *seat = gdk_display_get_default_seat (gtk_widget_get_display (widget));
  auto *keyboard = seat ? gdk_seat_get_keyboard (seat) : nullptr;
  return keyboard
         && (gdk_device_get_modifier_state (keyboard) & GDK_CONTROL_MASK);
}

using rgb = std::array<float, 3>;
rgb
_convert (rgb color, dt_colorspaces_color_profile_type_t from,
          dt_colorspaces_color_profile_type_t to)
{
  auto pixel = image_buffer::allocate (
      { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
  for (int c = 0; c < 4; ++c)
    pixel (0, 0, c) = c < 3 ? color[c] : 1;
  const auto out = lab_to_rgb (rgb_to_lab (pixel, from), to);
  return { out (0, 0, 0), out (0, 0, 1), out (0, 0, 2) };
}

// the color button speaks sRGB
GdkRGBA
_displayed (rgb color, dt_colorspaces_color_profile_type_t working)
{
  for (auto &v : color = _convert (color, working, DT_COLORSPACE_LIN_REC709))
    {
      v = std::clamp (v, 0.f, 1.f);
      v = v <= .0031308f ? 12.92f * v
                         : 1.055f * std::pow (v, 1 / 2.4f) - .055f;
    }
  return { color[0], color[1], color[2], 1 };
}

rgb
_chosen (const GdkRGBA &shown, dt_colorspaces_color_profile_type_t working)
{
  rgb color{ shown.red, shown.green, shown.blue };
  for (auto &v : color)
    v = v <= .04045f ? v / 12.92f : std::pow ((v + .055f) / 1.055f, 2.4f);
  return _convert (color, DT_COLORSPACE_LIN_REC709, working);
}

// one instance's shapes on the canvas and the controls around them. the scale,
// the selection and the preview belong to the panel, never to the edit
struct retoucher : std::enable_shared_from_this<retoucher>
{
  enum class mode
  {
    off,
    edit,
    draw
  };

  panel_context context;
  instance_id id;
  mode tool = mode::off;
  bool repeat = false, isolate = false, coverage = false, suppress = false,
       automatic = true;
  int layer = 0;
  std::vector<double> levels{ -1, 0, 1 };
  retouch_template next;
  std::optional<std::size_t> selected{}, hovered{};
  std::optional<int> cut{};
  std::optional<pixel_point> pointer{};
  double zoom = 0;

  std::shared_ptr<canvas_claim> claim{};
  std::optional<retouch_gesture> motion{};
  std::optional<gesture> token{};
  bool attached = true, updating = false;

  GtkWidget *count, *bar, *current, *edit;
  std::array<GtkWidget *, 4> drawings, algorithms;
  GtkWidget *isolated, *covered, *suppressed, *cut_button, *paste_button;
  GtkWidget *preview, *range, *measured;
  GtkWidget *shape, *list_tools, *opacity, *blur, *blur_type, *radius, *fill,
      *fill_mode, *color, *swatch, *brightness;
  GdkRGBA shown{};

  retoucher (const panel_context &context, instance_id id)
      : context (context), id (id)
  {
  }

  const instance *
  item () const
  {
    return context.find (id);
  }
  const operation_values &
  values () const
  {
    return present (context.find<operation_values> (id));
  }

  // the selection, unless its shape or the instance has gone. an undo applies
  // before its event reaches the panel
  std::optional<std::size_t>
  chosen () const
  {
    const auto *now = context.find<operation_values> (id);
    if (!now)
      return {};
    const auto &strokes = retouch_strokes (*now);
    return selected && *selected < strokes.size ()
                   && strokes[*selected].get<std::int32_t> ("layer") == layer
               ? selected
               : std::nullopt;
  }

  void
  send (operation_values v)
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ id, std::move (v), token });
  }

  void
  finish (bool cancel)
  {
    motion.reset ();
    if (const auto ending = std::exchange (token, {}))
      context.actions.send (context.editor.id (), end_drag{ *ending, cancel });
  }

  // the canvas shows the shapes only while this panel owns it
  bool
  take ()
  {
    if (claim && claim->active ())
      return true;
    if (!context.take_canvas)
      return false;
    const auto weak = weak_from_this ();
    const auto with = [weak] (auto fallback, auto action)
      {
        return [=] (const auto &...args)
          {
            const auto s = weak.lock ();
            return s ? action (*s, args...) : fallback;
          };
      };
    claim = context.take_canvas (
        { .drag
          = with (false,
                  [] (retoucher &s, drag_phase phase, const pointer_sample &p,
                      const canvas_frame &f) { return s.drag (phase, p, f); }),
          .hover =
              [weak] (std::optional<pointer_sample> p, const canvas_frame &f)
            {
              if (const auto s = weak.lock ())
                s->hover (p, f);
            },
          .scroll = with (false, [] (retoucher &s, const pointer_sample &p,
                                     double, double dy, const canvas_frame &f)
                            { return s.scroll (p, dy, f); }),
          .overlay =
              [weak] (GtkSnapshot *snapshot, const canvas_frame &f)
            {
              if (const auto s = weak.lock ())
                s->overlay (snapshot, f);
            },
          .key = with (false,
                       [] (retoucher &s, tool_key key)
                         {
                           if (key != tool_key::cancel || s.tool != mode::draw)
                             return false;
                           s.set_tool (mode::edit);
                           return true;
                         }),
          .view =
              [weak] (render_options &options)
            {
              if (const auto s = weak.lock ())
                s->view (options);
            },
          .ended =
              [weak]
            {
              if (const auto s = weak.lock ())
                s->stop ();
            } });
    return claim && claim->active ();
  }

  // the canvas is gone
  void
  stop ()
  {
    finish (true);
    tool = mode::off;
    isolate = coverage = suppress = false;
    hovered.reset ();
    pointer.reset ();
    if (attached)
      sync ();
  }

  void
  set_tool (mode m)
  {
    finish (true);
    if (m == mode::off || !take ())
      {
        claim.reset ();
        stop ();
        return;
      }
    tool = m;
    hovered.reset ();
    if (m == mode::draw)
      selected.reset ();
    claim->set_cursor (m == mode::draw ? "crosshair" : nullptr);
    claim->redraw ();
    sync ();
  }

  void
  toggle (bool &flag, bool value)
  {
    if (value && tool == mode::off)
      set_tool (mode::edit);
    flag = value && tool != mode::off;
    sync ();
    if (claim)
      claim->render ();
  }

  void
  set_layer (int n)
  {
    layer = std::clamp (n, 0, residual);
    selected.reset ();
    hovered.reset ();
    sync ();
    if (!claim)
      return;
    claim->redraw ();
    if (isolate || coverage)
      claim->render ();
  }

  void
  view (render_options &options) const
  {
    // a source can lie in a part that a later crop hides
    unframe (options, *context.editor.current (), id);
    const auto *entry = item ();
    if (!entry || !entry->enabled || !(isolate || coverage || suppress))
      return;
    auto fields = defaults (operation ("retouch").view);
    fields.at ("layer") = std::int32_t (layer);
    fields.at ("isolate") = isolate;
    fields.at ("coverage") = coverage;
    fields.at ("suppress") = suppress;
    if (!automatic)
      fields.at ("levels")
          = std::vector<float> (levels.begin (), levels.end ());
    options.view = operation_view{ id, std::move (fields) };
    // later operations expect a photograph, not one of its scales
    if (isolate && layer)
      options.through = id;
  }

  std::optional<retouch_hit>
  hit (const pointer_sample &p, const canvas_frame &f) const
  {
    const auto shown = f.project (id);
    if (!shown)
      return {};
    return hit_stroke (values (), layer, shown->bounds,
                       shown->normalize (f.map.reverse ({ p.x, p.y })));
  }

  bool
  drag (drag_phase phase, const pointer_sample &p, const canvas_frame &f)
  {
    if (phase == drag_phase::cancel)
      {
        finish (true);
        return true;
      }
    const auto shown = f.project (id);
    if (phase == drag_phase::begin)
      {
        const auto accepted = context.editor.accepted ();
        const auto *entry = find_instance (*accepted, id);
        if (!shown || !item () || !entry)
          return false;
        const auto at = shown->normalize (f.map.reverse ({ p.x, p.y }));
        const auto &base = std::get<operation_values> (entry->params);
        if (tool == mode::draw)
          {
            if (at.x < 0 || at.y < 0 || at.x >= 1 || at.y >= 1)
              return false;
            next.values.fields.at ("layer") = std::int32_t (layer);
            motion.emplace (base, shown->bounds, next, at);
          }
        else
          {
            const auto found = hit (p, f);
            selected = found ? std::optional (found->index) : std::nullopt;
            sync ();
            claim->redraw ();
            if (!found)
              return false;
            const auto turning = p.modifiers & GDK_CONTROL_MASK;
            motion.emplace (base, shown->bounds, *found, at,
                            !turning ? retouch_motion::move
                            : p.modifiers & GDK_SHIFT_MASK
                                ? retouch_motion::turn_both
                                : retouch_motion::turn);
          }
        token = context.actions.begin (context.editor.id (), id);
        if (!token)
          {
            motion.reset ();
            return false;
          }
      }
    if (!motion || !token || context.editor.dragging () != token)
      {
        finish (true);
        return true;
      }
    // a pen reports no pressure when it leaves the tablet
    if (shown && (phase != drag_phase::end || p.pressure > 0))
      if (auto v = motion->update (
              shown->normalize (f.map.reverse ({ p.x, p.y })), p.pressure))
        send (std::move (*v));
    // a listener of the last change can have ended it
    if (phase == drag_phase::end && motion)
      {
        const auto index = motion->index ();
        finish (false);
        const auto &strokes = retouch_strokes (values ());
        if (tool == mode::edit && index < strokes.size ()
            && copies (strokes[index]))
          next.source = mask_point{ strokes[index].get ("source_x"),
                                    strokes[index].get ("source_y") };
        if (tool == mode::draw && index < strokes.size () && !repeat)
          {
            set_tool (mode::edit);
            selected = index;
            sync ();
          }
      }
    claim->redraw ();
    return true;
  }

  void
  hover (std::optional<pointer_sample> p, const canvas_frame &f)
  {
    pointer = p ? std::optional (pixel_point{ p->x, p->y }) : std::nullopt;
    const auto found
        = p && item () && tool == mode::edit ? hit (*p, f) : std::nullopt;
    hovered = found ? std::optional (found->index) : std::nullopt;
    claim->redraw ();
  }

  bool
  scroll (const pointer_sample &p, double dy, const canvas_frame &f)
  {
    if (!dy || !item () || motion)
      return motion.has_value ();
    const float factor = std::pow (1.05f, float (-dy));
    const bool control = p.modifiers & GDK_CONTROL_MASK,
               shift = p.modifiers & GDK_SHIFT_MASK;
    if (tool == mode::draw)
      {
        if (control)
          {
            auto &v = std::get<float> (next.values.fields.at ("opacity"));
            v = std::clamp (v - .05f * float (dy), 0.f, 1.f);
          }
        else if (!shift)
          next.radius = std::clamp (next.radius * factor, .0005f, .5f);
        else if (next.kind == retouch_drawing::brush)
          next.hardness
              = std::clamp (next.hardness - .05f * float (dy), 0.f, 1.f);
        else
          next.border = std::clamp (next.border * factor, .0005f, .5f);
        claim->redraw ();
        sync ();
        return true;
      }
    const auto found = hit (p, f);
    const auto shown = f.project (id);
    if (!found || !shown)
      return false;
    auto v = values ();
    auto &s = retouch_strokes (v)[found->index];
    const auto domain = shown->bounds;
    if (control && shift)
      turn_stroke (s, domain, float (-dy * std::numbers::pi / 36));
    else if (control)
      s.fields.at ("opacity")
          = std::clamp (s.get ("opacity") - .05f * float (dy), 0.f, 1.f);
    else if (shift)
      soften_stroke (s, factor);
    else
      resize_stroke (s, domain, factor);
    selected = found->index;
    send (std::move (v));
    return true;
  }

  void
  overlay (GtkSnapshot *snapshot, const canvas_frame &f)
  {
    if (zoom != f.map.scale)
      {
        zoom = f.map.scale;
        gtk_widget_queue_draw (bar);
      }
    const auto shown = f.project (id);
    if (!shown || !item ())
      return;
    const auto top
        = f.map.forward ({ f.map.bounds.x - .5, f.map.bounds.y - .5 });
    const auto end
        = f.map.forward ({ f.map.bounds.x + f.map.bounds.width - .5,
                           f.map.bounds.y + f.map.bounds.height - .5 });
    const auto area
        = GRAPHENE_RECT_INIT (float (top.x), float (top.y),
                              float (end.x - top.x), float (end.y - top.y));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
    const auto draw = [&] (const operation_record &s, double strength)
      {
        const auto &shape = s.get<drawn_shape> ("shape");
        trace_shape (cr, shape, *shown, f.map);
        paint_trace (cr, strength);
        if (!copies (s))
          return;
        const auto source = source_shape (s, shown->bounds);
        const double dash[]{ 4, 4 };
        cairo_set_dash (cr, dash, 2, 0);
        trace_shape (cr, source, *shown, f.map);
        paint_trace (cr, strength);
        const auto a = f.map.forward (
            shown->forward (shape_center (source, shown->bounds)));
        const auto b = f.map.forward (
            shown->forward (shape_center (shape, shown->bounds)));
        cairo_move_to (cr, a.x, a.y);
        cairo_line_to (cr, b.x, b.y);
        paint_trace (cr, strength / 2);
        cairo_set_dash (cr, nullptr, 0, 0);
      };
    const auto &strokes = retouch_strokes (values ());
    for (std::size_t i = 0; i < strokes.size (); ++i)
      if (strokes[i].get<std::int32_t> ("layer") == layer)
        draw (strokes[i],
              i == selected || i == hovered || tool == mode::draw ? 1 : .5);
    if (tool == mode::draw && !motion && pointer)
      {
        const auto at = shown->normalize (f.map.reverse (*pointer));
        if (auto preview
            = retouch_gesture (defaults ("retouch"), shown->bounds, next, at)
                  .update (at))
          draw (retouch_strokes (*preview)[0], 1);
      }
    cairo_destroy (cr);
  }

  // what the controls below the list refer to
  const operation_record &
  subject () const
  {
    const auto index = chosen ();
    return index ? retouch_strokes (values ())[*index] : next.values;
  }

  // a control changes the selected shape and those drawn later
  void
  change (const std::vector<std::pair<const char *, field_value>> &fields)
  {
    if (!attached || !item ())
      return;
    for (const auto &[key, v] : fields)
      next.values.fields.at (key) = v;
    const auto index = chosen ();
    if (!index)
      return sync ();
    auto v = values ();
    for (const auto &[key, value] : fields)
      retouch_strokes (v)[*index].fields.at (key) = value;
    send (std::move (v));
  }

  bauhaus::change
  slide (const char *key, double scale = 1)
  {
    return
        [weak = weak_from_this (), key, scale] (drag_phase phase, double value)
      {
        const auto s = weak.lock ();
        if (!s || !s->attached)
          return;
        if (phase == drag_phase::begin)
          {
            if (s->chosen ())
              s->token
                  = s->context.actions.begin (s->context.editor.id (), s->id);
          }
        else if (phase == drag_phase::update)
          s->change ({ { key, float (value / scale) } });
        else
          s->finish (phase == drag_phase::cancel);
      };
  }

  void
  set_algorithm (int n)
  {
    // the choice is for new shapes unless control asks for the selected one
    if (selected && _control_held (algorithms[n]))
      change ({ { "algorithm", std::int32_t (n) } });
    else
      next.values.fields.at ("algorithm") = std::int32_t (n);
    sync ();
    if (claim)
      claim->redraw ();
  }

  void
  apply_color (rgb v)
  {
    change ({ { "fill", std::int32_t (1) },
              { "red", v[0] },
              { "green", v[1] },
              { "blue", v[2] } });
  }

  void
  pick ()
  {
    // picking takes the canvas. the selection stays
    context.pick (id,
                  [weak = weak_from_this ()] (rgb v)
                    {
                      if (const auto s = weak.lock (); s && s->attached)
                        s->apply_color (v);
                    });
  }

  void
  edit_list (auto action)
  {
    if (!attached || !item ())
      return;
    auto v = values ();
    action (retouch_strokes (v));
    if (v != values ())
      send (std::move (v));
    sync ();
    if (claim)
      claim->redraw ();
  }

  // action (list, index of the selected shape)
  void
  edit_selected (auto action)
  {
    edit_list (
        [&] (auto &list)
          {
            if (const auto index = chosen ())
              action (list, *index);
          });
  }

  void
  remove ()
  {
    edit_selected (
        [&] (auto &list, std::size_t index)
          {
            selected.reset ();
            hovered.reset ();
            list.erase (list.begin () + index);
          });
  }

  void
  duplicate ()
  {
    edit_selected (
        [&] (auto &list, std::size_t index)
          {
            auto copy = list[index];
            move_shape (std::get<drawn_shape> (copy.fields.at ("shape")), .02f,
                        .02f);
            selected = list.size ();
            list.push_back (std::move (copy));
          });
  }

  // the order only matters within a scale
  void
  shift (int step)
  {
    edit_selected (
        [&] (auto &list, std::size_t index)
          {
            for (auto i = std::ptrdiff_t (index) + step;
                 i >= 0 && i < std::ptrdiff_t (list.size ()); i += step)
              if (list[i].template get<std::int32_t> ("layer") == layer)
                {
                  std::swap (list[i], list[index]);
                  selected = i;
                  return;
                }
          });
  }

  void
  paste ()
  {
    if (const auto from = std::exchange (cut, {}))
      edit_list (
          [&] (auto &list)
            {
              for (auto &s : list)
                if (s.template get<std::int32_t> ("layer") == *from)
                  s.fields.at ("layer") = std::int32_t (layer);
            });
  }

  void
  draw_bar (const paint_context &ctx) const
  {
    if (!attached || !item ())
      return;
    const auto &p = values ();
    const int scales = p.get<std::int32_t> ("scales"),
              merge = p.get<std::int32_t> ("merge");
    const double w = double (ctx.width) / (residual + 1), h = ctx.height;
    auto *cr = ctx.cr;
    const auto box
        = [&] (int i, double y, double height, double r, double g, double b)
      {
        cairo_set_source_rgb (cr, r, g, b);
        cairo_rectangle (cr, i * w + .5, y, w - 1, height);
        cairo_fill (cr);
      };
    for (int i = 0; i <= residual; ++i)
      {
        const bool detail = i > 0 && i <= scales;
        const double gray = i == 0                ? .1
                            : i == residual       ? .8
                            : !detail             ? .15
                            : merge && i >= merge ? .5
                                                  : .35;
        box (i, 5, h - 10, gray, gray, gray);
        if (detail && std::ldexp (zoom, i - 1) >= 1)
          box (i, 0, 3, .5, .5, .5);
        if (std::ranges::any_of (
                retouch_strokes (p), [i] (const auto &s)
                  { return s.template get<std::int32_t> ("layer") == i; }))
          box (i, h - 3, 3, .75, .5, 0);
      }
    const double dot = layer == residual ? .15 : .8;
    cairo_set_source_rgb (cr, dot, dot, dot);
    cairo_arc (cr, (layer + .5) * w, h / 2, std::min (w, h) / 5, 0, 2 * G_PI);
    cairo_fill (cr);
  }

  void
  sync ()
  {
    const auto *entry = item ();
    if (!attached || !entry)
      return;
    updating = true;
    const auto &strokes = retouch_strokes (values ());
    selected = chosen ();
    if (hovered && *hovered >= strokes.size ())
      hovered.reset ();
    const auto press = [] (GtkWidget *button, bool on)
      { gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (button), on); };
    press (edit, tool == mode::edit);
    for (int i = 0; i < 4; ++i)
      {
        press (drawings[i],
               tool == mode::draw && next.kind == retouch_drawing (i));
        press (algorithms[i],
               next.values.get<std::int32_t> ("algorithm") == i);
      }
    press (isolated, isolate);
    press (covered, coverage);
    press (suppressed, suppress);
    press (cut_button, cut.has_value ());
    gtk_widget_set_sensitive (
        cut_button, cut
                        || std::ranges::any_of (
                            strokes,
                            [&] (const auto &s)
                              {
                                return s.template get<std::int32_t> ("layer")
                                       == layer;
                              }));
    gtk_widget_set_sensitive (paste_button, cut.has_value ());
    gtk_widget_set_visible (preview, isolate && layer > 0 && layer < residual);
    press (measured, automatic);

    const auto text = [] (GtkWidget *label, const std::string &s)
      { gtk_label_set_text (GTK_LABEL (label), s.c_str ()); };
    text (count, std::string (_ ("shapes:")) + " "
                     + std::to_string (strokes.size ()));
    text (current, std::string (_ ("current:")) + " "
                       + (layer == residual ? std::string (_ ("residual"))
                                            : std::to_string (layer)));
    const auto &s = subject ();
    const int algorithm = s.get<std::int32_t> ("algorithm");
    text (shape, std::string (_ ("shape selected:")) + " "
                     + (selected ? std::string (_ (algorithm_names[algorithm]))
                                       + " " + std::to_string (*selected + 1)
                                 : _ ("none")));
    gtk_widget_set_sensitive (list_tools, selected.has_value ());
    bauhaus::set_value (opacity, 100 * s.get ("opacity"));
    gtk_widget_set_visible (blur, algorithm == int (repair::blur));
    bauhaus::set_choice (blur_type, s.get<std::int32_t> ("blur"));
    bauhaus::set_value (radius, s.get ("radius"));
    gtk_widget_set_visible (fill, algorithm == int (repair::fill));
    const int kind = s.get<std::int32_t> ("fill");
    bauhaus::set_choice (fill_mode, kind);
    gtk_widget_set_visible (color, kind == 1);
    bauhaus::set_value (brightness, s.get ("brightness"));
    shown = _displayed ({ s.get ("red"), s.get ("green"), s.get ("blue") },
                        context.editor.current ()->working);
    gtk_color_dialog_button_set_rgba (GTK_COLOR_DIALOG_BUTTON (swatch),
                                      &shown);
    gtk_widget_queue_draw (bar);
    updating = false;
  }

  void build (GtkWidget *root);
  void unbind ();
};

void
retoucher::build (GtkWidget *root)
{
  const auto weak = weak_from_this ();
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_prepend (GTK_BOX (root), box);
  const auto label = [] (GtkWidget *parent)
    {
      auto *w = gtk_label_new (nullptr);
      gtk_label_set_xalign (GTK_LABEL (w), 0);
      gtk_box_append (GTK_BOX (parent), w);
      return w;
    };
  const auto button = [weak] (GtkWidget *parent, const char *name,
                              const char *tooltip, auto action)
    {
      auto *w = gtk_button_new_with_label (name);
      if (tooltip)
        gtk_widget_set_tooltip_text (w, tooltip);
      gtk_box_append (GTK_BOX (parent), w);
      gtk::on (w, "clicked",
               [weak, action]
                 {
                   if (const auto s = weak.lock (); s && s->attached)
                     action (*s);
                 });
      return w;
    };
  const auto toggle = [weak] (GtkWidget *parent, const char *name,
                              const char *tooltip, auto action)
    {
      auto *w = gtk_toggle_button_new_with_label (name);
      gtk_widget_set_tooltip_text (w, tooltip);
      gtk_box_append (GTK_BOX (parent), w);
      gtk::on (w, "toggled",
               [weak, action, w]
                 {
                   if (const auto s = weak.lock ();
                       s && s->attached && !s->updating)
                     action (*s, bool (gtk_toggle_button_get_active (
                                     GTK_TOGGLE_BUTTON (w))));
                 });
      return w;
    };

  count = label (box);
  gtk_widget_set_tooltip_text (count,
                               _ ("to add a shape select an algorithm and a "
                                  "shape type and click on the image.\n"
                                  "shapes are added to the current scale"));
  auto *row = _row (box);
  edit = toggle (row, _ ("edit"),
                 _ ("show and edit shapes on the current scale"),
                 [] (retoucher &s, bool on)
                   { s.set_tool (on ? mode::edit : mode::off); });
  const char *add[]{ _ ("add circle"), _ ("add ellipse"), _ ("add path"),
                     _ ("add brush") };
  for (int i = 0; i < 4; ++i)
    drawings[i] = toggle (row, _ (drawing_names[i]), add[i],
                          [i] (retoucher &s, bool on)
                            {
                              s.repeat = _control_held (s.drawings[i]);
                              s.next.kind = retouch_drawing (i);
                              s.set_tool (on ? mode::draw : mode::edit);
                            });
  row = _row (box);
  const char *activate[]{ _ ("activate cloning tool"),
                          _ ("activate healing tool"),
                          _ ("activate blur tool"), _ ("activate fill tool") };
  for (int i = 0; i < 4; ++i)
    algorithms[i]
        = toggle (row, _ (algorithm_names[i]),
                  (std::string (activate[i]) + "\n"
                   + _ ("ctrl+click to change tool for current form"))
                      .c_str (),
                  [i] (retoucher &s, bool) { s.set_algorithm (i); });

  current = label (box);
  bar = drawing_area (_ ("current scale"), 140, 32,
                      [weak] (const paint_context &ctx)
                        {
                          if (const auto s = weak.lock ())
                            s->draw_bar (ctx);
                        });
  gtk_widget_set_focusable (bar, true);
  gtk_widget_set_tooltip_text (
      bar,
      _ ("dot indicates the current scale\n"
         "top line indicates that the scale is visible at current zoom level\n"
         "bottom line indicates that the scale has shapes on it"));
  gtk_box_append (GTK_BOX (box), bar);
  bind_input (bar,
              { .drag =
                    [weak] (drag_phase phase, pointer_sample p)
                  {
                    const auto s = weak.lock ();
                    if (!s || phase != drag_phase::begin)
                      return;
                    gtk_widget_grab_focus (s->bar);
                    s->set_layer (
                        int (p.x * (residual + 1)
                             / std::max (1, gtk_widget_get_width (s->bar))));
                  },
                .scroll =
                    [weak] (pointer_sample, double, double dy)
                  {
                    const auto s = weak.lock ();
                    if (!s || !dy)
                      return false;
                    s->set_layer (s->layer + (dy < 0 ? 1 : -1));
                    return true;
                  },
                .key =
                    [weak] (guint key, GdkModifierType)
                  {
                    const auto s = weak.lock ();
                    if (!s || (key != GDK_KEY_Left && key != GDK_KEY_Right))
                      return false;
                    s->set_layer (s->layer + (key == GDK_KEY_Right ? 1 : -1));
                    return true;
                  },
                .double_click =
                    [weak] (pointer_sample)
                  {
                    if (const auto s = weak.lock ())
                      s->toggle (s->isolate, !s->isolate);
                  } });
  row = _row (box);
  isolated = toggle (row, _ ("scale"), _ ("display wavelet scale"),
                     [] (retoucher &s, bool on) { s.toggle (s.isolate, on); });
  covered = toggle (row, _ ("masks"), _ ("display masks"),
                    [] (retoucher &s, bool on) { s.toggle (s.coverage, on); });
  suppressed
      = toggle (row, _ ("off"), _ ("temporarily switch off shapes"),
                [] (retoucher &s, bool on) { s.toggle (s.suppress, on); });
  cut_button = toggle (row, _ ("cut"), _ ("cut shapes from current scale"),
                       [] (retoucher &s, bool on)
                         {
                           s.cut = on ? std::optional (s.layer) : std::nullopt;
                           s.sync ();
                         });
  paste_button
      = button (row, _ ("paste"), _ ("paste cut shapes to current scale"),
                [] (retoucher &s) { s.paste (); });

  preview = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  gtk_box_append (GTK_BOX (box), preview);
  range = bauhaus::range (
      _ ("preview levels"), { -3, 3, .01, 0, 2 }, levels, levels,
      [weak] (drag_phase phase, const std::vector<double> &v)
        {
          const auto s = weak.lock ();
          if (!s || !s->attached || phase != drag_phase::update)
            return;
          s->levels = v;
          for (int i : { 1, 2 })
            s->levels[i] = std::max (s->levels[i], s->levels[i - 1] + .05);
          s->automatic = false;
          s->sync ();
          if (s->claim)
            s->claim->render ();
        });
  gtk_widget_set_tooltip_text (range, _ ("adjust preview levels"));
  gtk_box_append (GTK_BOX (preview), range);
  measured = toggle (preview, _ ("auto levels"), _ ("auto levels"),
                     [] (retoucher &s, bool on)
                       {
                         s.automatic = on;
                         if (s.claim)
                           s.claim->render ();
                       });

  box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_append (GTK_BOX (root), box);
  shape = label (box);
  gtk_widget_set_tooltip_text (shape, _ ("click on a shape to select it,\nto "
                                         "unselect click on an empty space"));
  list_tools = _row (box);
  button (list_tools, _ ("delete"), _ ("delete this shape"),
          [] (retoucher &s) { s.remove (); });
  button (list_tools, _ ("duplicate"), _ ("duplicate this shape"),
          [] (retoucher &s) { s.duplicate (); });
  button (list_tools, _ ("up"), _ ("move up"),
          [] (retoucher &s) { s.shift (-1); });
  button (list_tools, _ ("down"), _ ("move down"),
          [] (retoucher &s) { s.shift (1); });
  opacity = bauhaus::slider (_ ("mask opacity"), { 0, 100, 1, 100, 0 }, 100,
                             slide ("opacity", 100));
  gtk_box_append (GTK_BOX (box), opacity);

  const auto choose
      = [weak] (const char *name, std::vector<bauhaus::option> options,
                const char *key)
    {
      return bauhaus::chooser (name, options, 0,
                               [weak, key] (int n)
                                 {
                                   if (const auto s = weak.lock ();
                                       s && !s->updating)
                                     s->change ({ { key, std::int32_t (n) } });
                                 });
    };
  blur = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_append (GTK_BOX (box), blur);
  blur_type
      = choose (_ ("blur type"),
                { { 0, _ ("gaussian") }, { 1, _ ("bilateral") } }, "blur");
  radius = bauhaus::slider (_ ("blur radius"), { .1, 200, .1, 10, 1 }, 10,
                            slide ("radius"));
  gtk_box_append (GTK_BOX (blur), blur_type);
  gtk_box_append (GTK_BOX (blur), radius);

  fill = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_append (GTK_BOX (box), fill);
  fill_mode = choose (_ ("fill mode"),
                      { { 0, _ ("erase") }, { 1, _ ("color") } }, "fill");
  gtk_widget_set_tooltip_text (
      fill_mode, _ ("erase the detail or fills with chosen color"));
  gtk_box_append (GTK_BOX (fill), fill_mode);
  color = _row (fill);
  auto *dialog = gtk_color_dialog_new ();
  gtk_color_dialog_set_title (dialog, _ ("select fill color"));
  gtk_color_dialog_set_with_alpha (dialog, false);
  swatch = gtk_color_dialog_button_new (dialog);
  gtk_accessible_update_property (GTK_ACCESSIBLE (swatch),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ ("select fill color"), -1);
  gtk_box_append (GTK_BOX (color), swatch);
  gtk::on (swatch, "notify::rgba",
           [weak]
             {
               const auto s = weak.lock ();
               if (!s || !s->attached || s->updating)
                 return;
               const auto &rgba = *gtk_color_dialog_button_get_rgba (
                   GTK_COLOR_DIALOG_BUTTON (s->swatch));
               if (!gdk_rgba_equal (&rgba, &s->shown))
                 s->apply_color (
                     _chosen (rgba, s->context.editor.current ()->working));
             });
  auto *picker = button (color, _ ("pick"), _ ("pick fill color from image"),
                         [] (retoucher &s) { s.pick (); });
  gtk_widget_set_sensitive (picker, bool (context.pick));
  brightness = bauhaus::slider (_ ("brightness"), { -1, 1, .01, 0, 2 }, 0,
                                slide ("brightness"));
  gtk_box_append (GTK_BOX (fill), brightness);
  sync ();
}

void
retoucher::unbind ()
{
  // a drag still ends on the canvas before the panel lets go
  claim.reset ();
  finish (true);
  attached = false;
  unbind_input (bar);
  for (auto *w : { opacity, radius, brightness })
    bauhaus::set_change (w, {});
  bauhaus::set_range_change (range, {});
}
}

panel_content
retouch_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto state = std::make_shared<retoucher> (context, id);
  state->build (panel.widget);
  panel.primary = state->edit;
  panel.refresh
      = [refresh = std::move (panel.refresh), state] (const instance &item)
    {
      refresh (item);
      state->sync ();
      if (state->claim)
        state->claim->redraw ();
    };
  panel.unbind = [unbind = std::move (panel.unbind), state]
    {
      state->unbind ();
      unbind ();
    };
  return panel;
}
}
