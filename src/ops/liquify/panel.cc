/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/frame_output.h"
#include "tool.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"
#include "ui/masks/options.hpp"

#include <algorithm>
#include <format>
#include <numbers>
#include <utility>

namespace dt::ops
{
namespace
{
enum class tool
{
  point,
  line,
  curve,
  edit,
  off
};
const char *
_hint (tool mode, warp_handle handle)
{
  switch (mode)
    {
    case tool::point:
      return _ (
          "<b>add point</b>: click and drag\n<b>size</b>: scroll - "
          "<b>strength</b>: shift+scroll - <b>direction</b>: ctrl+scroll");
    case tool::line:
      return _ (
          "<b>add line</b>: click\n<b>size</b>: scroll - "
          "<b>strength</b>: shift+scroll - <b>direction</b>: ctrl+scroll");
    case tool::curve:
      return _ (
          "<b>add curve</b>: click\n<b>size</b>: scroll - "
          "<b>strength</b>: shift+scroll - <b>direction</b>: ctrl+scroll");
    case tool::edit:
      break;
    case tool::off:
      return "";
    }
  switch (handle)
    {
    case warp_handle::path:
      return _ (
          "<b>add node</b>: ctrl+click - <b>remove path</b>: right-click\n"
          "<b>toggle line/curve</b>: ctrl+alt+click");
    case warp_handle::knot:
      return _ ("<b>move</b>: click and drag - <b>show/hide feathering "
                "controls</b>: click\n"
                "<b>autosmooth, cusp, smooth, symmetrical</b>: ctrl+click"
                " - <b>remove</b>: right-click");
    case warp_handle::first:
    case warp_handle::second:
      return _ ("<b>shape of path</b>: drag");
    case warp_handle::radius:
      return _ ("<b>radius</b>: drag");
    case warp_handle::center:
      return _ ("<b>hardness (center)</b>: drag");
    case warp_handle::feather:
      return _ ("<b>hardness (feather)</b>: drag");
    case warp_handle::strength:
      return _ ("<b>strength</b>: drag\n"
                "<b>linear, grow, and shrink</b>: ctrl+click");
    case warp_handle::none:
      return _ ("click to edit nodes");
    }
  std::unreachable ();
}

constexpr float pi = std::numbers::pi_v<float>;
const setting<double> radius{
  "plugins/darkroom/liquify", "radius", "", 0, 0, 1e8
},
    strength{ "plugins/darkroom/liquify", "strength", "", 0, 0, 1e8 },
    angle{ "plugins/darkroom/liquify", "angle", "", 0, -pi, pi };

void
_icon (cairo_t *cr, tool mode, int w, int h, bool active)
{
  const double s = std::min ({ w, h, 18 });
  cairo_translate (cr, (w - s) / 2, (h - s) / 2);
  cairo_scale (cr, s, s);
  cairo_set_source_rgba (cr, 1, 1, 1, active ? 1 : .5);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_width (cr, .2);
  switch (mode)
    {
    case tool::point:
      cairo_arc (cr, .5, .5, .2, 0, 2 * pi);
      cairo_fill (cr);
      break;
    case tool::line:
      cairo_move_to (cr, .1, .9);
      cairo_line_to (cr, .9, .1);
      cairo_stroke (cr);
      break;
    case tool::curve:
      cairo_move_to (cr, .1, .9);
      cairo_curve_to (cr, .1, .5, .5, .1, .9, .1);
      cairo_stroke (cr);
      break;
    case tool::edit:
      {
        constexpr std::array dash{ .2, .2 };
        cairo_set_dash (cr, dash.data (), 2, 0);
        cairo_set_line_width (cr, .1);
        cairo_arc (cr, .75, .75, .75, 2.8, 4.7124);
        cairo_stroke (cr);
        cairo_rectangle (cr, .2, 0, .4, .4);
        cairo_fill (cr);
        cairo_move_to (cr, .4, .2);
        cairo_line_to (cr, .9, .7);
        cairo_line_to (cr, .6, .94);
        cairo_close_path (cr);
        cairo_fill (cr);
        break;
      }
    case tool::off:
      break;
    }
}

void
_paint (cairo_t *cr, const liquify_settings &p,
        const std::set<std::size_t> &selected, warp_hit hot, tool mode,
        bool stamps, float scale)
{
  const auto move
      = [&] (warp_point q) { cairo_move_to (cr, q.real (), q.imag ()); };
  const auto line
      = [&] (warp_point q) { cairo_line_to (cr, q.real (), q.imag ()); };
  const auto circle = [&] (warp_point q, float r)
    {
      cairo_new_sub_path (cr);
      cairo_arc (cr, q.real (), q.imag (), r, 0, 2 * pi);
    };
  const auto arrow = [&] (warp_point q, float phi, float size)
    {
      move (q);
      line (q + std::polar (size, phi + 2.6f));
      line (q + std::polar (size, phi - 2.6f));
      cairo_close_path (cr);
    };
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_push_group (cr);
  cairo_set_source_rgb (cr, .9, .9, 0);
  if (stamps)
    warp_stamps (p, [&] (const warp_node &n, bool)
                   { circle (n.point, std::abs (n.radius)); });
  for (const auto &n : p.nodes)
    circle (n.point, std::abs (n.radius));
  cairo_fill (cr);
  cairo_pop_group_to_source (cr);
  cairo_paint_with_alpha (cr, .25);
  if (stamps)
    {
      cairo_push_group (cr);
      cairo_set_line_width (cr, 1 / scale);
      cairo_set_source_rgb (cr, .9, .9, 0);
      warp_stamps (p,
                   [&] (const warp_node &n, bool)
                     {
                       move (n.point);
                       line (n.point + n.strength);
                       circle (n.point, 3.5f / scale);
                       arrow (n.point + n.strength,
                              std::arg (n.strength)
                                  + (n.mode == warp_mode::shrink ? pi : 0),
                              2.3f / scale);
                     });
      cairo_stroke (cr);
      cairo_pop_group_to_source (cr);
      cairo_paint_with_alpha (cr, .5);
    }
  for (std::size_t i = 0; i < p.nodes.size (); ++i)
    {
      const auto &n = p.nodes[i];
      const warp_point q = n.point;
      const auto finish = [&] (warp_handle handle, bool filled = false)
        {
          const bool bright
              = (hot.handle == handle && hot.index == i)
                || (handle == warp_handle::knot && selected.contains (i));
          cairo_set_source_rgba (cr, .3, .3, .3, .8);
          if (!filled)
            {
              cairo_set_line_width (cr, 3 / scale);
              cairo_stroke_preserve (cr);
            }
          const double gray = bright ? 1 : .8;
          cairo_set_source_rgb (cr, gray, gray, gray);
          if (filled)
            {
              cairo_fill_preserve (cr);
              cairo_set_source_rgba (cr, .3, .3, .3, .8);
            }
          cairo_set_line_width (cr, 2 / scale);
          cairo_stroke (cr);
        };
      if (n.segment != warp_segment::start)
        {
          const auto &prev = p.nodes[i - 1];
          move (prev.point);
          if (n.segment == warp_segment::line)
            line (q);
          else
            cairo_curve_to (cr, n.first.real (), n.first.imag (),
                            n.second.real (), n.second.imag (), q.real (),
                            q.imag ());
          finish (warp_handle::path);
          if (mode == tool::edit && n.segment == warp_segment::curve)
            {
              const auto control
                  = [&] (const warp_node &k, warp_point at, warp_handle h)
                {
                  if (k.joint == warp_joint::autosmooth)
                    return;
                  move (k.point);
                  line (at);
                  finish (h);
                  circle (at, 3.5f / scale);
                  finish (h, true);
                };
              control (prev, n.first, warp_handle::first);
              control (n, n.second, warp_handle::second);
            }
        }
      if (mode == tool::edit)
        {
          circle (q, std::abs (n.radius));
          finish (warp_handle::radius);
          circle (q + n.radius, 3.5f / scale);
          finish (warp_handle::radius, true);
          if (selected.contains (i))
            {
              const auto hardness
                  = [&] (float t, warp_handle h, float rotation)
                {
                  circle (q, std::abs (n.radius) * t);
                  finish (h);
                  arrow (q + n.radius * t, std::arg (n.radius) + rotation,
                         7 / scale);
                  finish (h, true);
                };
              hardness (n.center, warp_handle::center, 0);
              hardness (n.feather, warp_handle::feather, pi);
            }
        }
      if (n.mode == warp_mode::linear)
        {
          move (q);
          line (q + n.strength);
        }
      else
        circle (q, std::abs (n.strength));
      finish (warp_handle::strength);
      const float w = 9 / scale;
      switch (n.joint)
        {
        case warp_joint::autosmooth:
          circle (q, w / 2);
          break;
        case warp_joint::cusp:
          arrow (q - warp_point{ 0, w / 2 }, -pi / 2, w);
          break;
        case warp_joint::smooth:
        case warp_joint::symmetrical:
          cairo_save (cr);
          cairo_translate (cr, q.real (), q.imag ());
          if (n.joint == warp_joint::smooth)
            cairo_rotate (cr, pi / 4);
          cairo_rectangle (cr, -w / 2, -w / 2, w, w);
          cairo_restore (cr);
          break;
        }
      finish (warp_handle::knot, true);
      arrow (q + n.strength,
             std::arg (n.strength) + (n.mode == warp_mode::shrink ? pi : 0),
             7 / scale);
      finish (warp_handle::strength, true);
    }
}

liquify_settings
_shown (liquify_settings p, const edit_projection &view)
{
  const auto b = view.bounds;
  const double size = std::max (b.width, b.height);
  const std::function<pixel_point (pixel_point)> project = [&] (pixel_point q)
    {
      return view.forward (
          point_in<space::input>{ b.x + q.x * size, b.y + q.y * size });
    };
  for (auto &node : p.nodes)
    node = node.mapped (project);
  return p;
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  std::array<GtkWidget *, 4> buttons{};
  GtkLabel *count{};
  gtk::connections links{};
  std::shared_ptr<canvas_claim> claim{};
  tool mode = tool::off;
  bool continuous = false;
  bool bound = true, repeat = false, pressed = false, dirty = false;
  liquify_settings saved{}, draft{};
  std::optional<valid_edit> source;
  std::set<std::size_t> selected{};
  warp_hit hot{};
  warp_point start{};
  GdkModifierType mods{};
  float size = 1, pixels = 1;
  double radius_px = 0, strength_px = 0, phi = 0;

  controls (const panel_context &c, instance_id target)
      : context (c), id (target)
  {
    saved = draft = *c.find<liquify_settings> (id);
    source = c.editor.current ();
    if (auto *prefs = context.preferences)
      {
        radius_px = prefs->get (radius);
        strength_px = prefs->get (strength);
        phi = prefs->get (angle);
      }
  }

  bool
  creating () const
  {
    return mode < tool::edit;
  }
  bool
  drawing () const
  {
    return pressed || draft.nodes.size () != saved.nodes.size ();
  }
  void
  sync ()
  {
    const auto total = std::ranges::count (draft.nodes, warp_segment::start,
                                           &warp_node::segment);
    const auto text = std::format ("{} | {}", total, draft.nodes.size ());
    if (text != gtk_label_get_text (count))
      gtk_label_set_text (count, text.c_str ());
    for (std::size_t i = 0; i < buttons.size (); ++i)
      {
        gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (buttons[i]),
                                      mode == tool (i));
        gtk_widget_queue_draw (buttons[i]);
      }
    if (claim)
      claim->redraw ();
  }
  void
  choose (tool next, bool multiple = false)
  {
    pressed = false;
    dirty = false;
    hot = {};
    selected.clear ();
    draft = saved;
    mode = next;
    if (creating () && draft.nodes.size () == liquify_settings::limit)
      mode = tool::edit;
    repeat = multiple;
    if (mode == tool::off)
      claim.reset ();
    else if (!claim)
      take ();
    sync ();
  }

  void
  refresh ()
  {
    if (!bound || source == context.editor.current ())
      return;
    const auto *item = context.find (id);
    if (!item)
      return;
    auto now = item->params.as<liquify_settings> ();
    const auto next = context.editor.current ();
    const bool moved
        = drawing () && source && !same_control_input (*source, next, *item);
    source = next;
    if (moved || saved != now)
      {
        saved = std::move (now);
        choose (mode == tool::off ? tool::off : tool::edit);
      }
  }

  void
  remember ()
  {
    if (auto *prefs = context.preferences)
      {
        prefs->set (radius, radius_px);
        prefs->set (strength, strength_px);
        prefs->set (angle, phi);
      }
  }

  std::optional<warp_projection>
  projection (const canvas_frame &f) const
  {
    const auto *item = context.find (id);
    if (!f.original || !item)
      return {};
    return project_warp (f.image->frame->projection, *f.image->request,
                         context.editor.current (), *item);
  }

  struct cursor
  {
    warp_point point;
    warp_hit hit;
    control_projection before;
  };

  std::optional<cursor>
  position (pointer_sample p, const canvas_frame &f)
  {
    auto view = projection (f);
    if (!view || !view->current)
      return {};
    const auto b = view->after.bounds;
    const auto screen = f.map.reverse ({ p.x, p.y });
    const auto q = view->after.reverse (screen);
    size = std::max (b.width, b.height);
    pixels = float (size * f.map.scale * view->scale);
    if (!pressed && draft.nodes.size () == saved.nodes.size ())
      draft = saved.in (control_space::input, view->before);
    warp_hit hit;
    if (!creating () && !pressed)
      hit = warp_pick (_shown (draft, view->after), selected,
                       { float (screen.x), float (screen.y) },
                       8 / f.map.scale);
    return cursor{ { float ((q.x - b.x) / size), float ((q.y - b.y) / size) },
                   hit,
                   std::move (view->before) };
  }

  void
  preview (warp_point q)
  {
    if (draft.nodes.size () == saved.nodes.size ())
      {
        auto *root = GTK_WIDGET (gtk_widget_get_root (buttons[0]));
        const double extent = root ? std::min (gtk_widget_get_width (root),
                                               gtk_widget_get_height (root))
                                   : pixels;
        const double unit = .09 * extent * size / pixels;
        if (radius_px < .1 * unit || radius_px > 3 * unit)
          radius_px = .25 * unit + .75 * radius_px;
        if (strength_px < .5 * radius_px || strength_px > 2 * radius_px)
          strength_px = .375 * radius_px + .75 * strength_px;
        remember ();
        draft.nodes.push_back (
            { .point = q,
              .radius = float (radius_px / size),
              .strength
              = std::polar (float (strength_px / size), float (phi)) });
        sync ();
      }
    draft.nodes.back ().point = q;
    if (mode == tool::curve)
      smooth_warps (draft);
  }

  void
  commit (const control_projection &path)
  {
    smooth_warps (draft);
    const auto next = repeat && creating () ? mode : tool::edit;
    if (saved.in (control_space::input, path) != draft)
      {
        const auto authored = draft.in (control_space::original, path);
        saved = authored;
        source.reset ();
        if (context.actions.send (context.editor.id (),
                                  replace_settings{ id, authored })
            == action_result::rejected)
          refresh ();
      }
    if (!bound || !context.find (id))
      return;
    draft = saved;
    if (creating ())
      choose (next, repeat);
    else
      sync ();
  }

  bool
  drag (drag_phase phase, pointer_sample p, const canvas_frame &f)
  {
    if (phase == drag_phase::cancel)
      {
        if (pressed)
          choose (tool::edit);
        return true;
      }
    refresh ();
    const auto point = position (p, f);
    if (!point)
      {
        if (pressed && phase == drag_phase::end)
          choose (tool::edit);
        return false;
      }
    const auto q = point->point;
    if (phase == drag_phase::begin)
      {
        if (creating ())
          preview (q);
        else
          {
            hot = point->hit;
            if (hot.handle == warp_handle::none)
              {
                selected.clear ();
                sync ();
                return false;
              }
          }
        pressed = true;
        mods = p.modifiers;
        start = q;
        dirty = false;
        return true;
      }
    if (!pressed)
      return false;
    dirty |= std::abs (q - start) * pixels >= 3;
    if (dirty)
      {
        if (mode == tool::point)
          draft.nodes.back ().strength = q - start;
        else if (mode == tool::edit && hot.handle != warp_handle::none)
          warp_drag (draft, hot, q);
      }
    if (phase == drag_phase::end)
      {
        pressed = false;
        if (mode == tool::line || mode == tool::curve)
          {
            if (draft.nodes.size () == liquify_settings::limit)
              commit (point->before);
            else
              {
                const auto &last = draft.nodes.back ();
                draft.nodes.push_back ({ .segment = mode == tool::line
                                                        ? warp_segment::line
                                                        : warp_segment::curve,
                                         .point = q,
                                         .radius = std::abs (last.radius),
                                         .strength = last.strength,
                                         .first = last.point,
                                         .second = q });
              }
          }
        else
          {
            if (!dirty && mode == tool::edit)
              {
                if (mods & GDK_CONTROL_MASK)
                  {
                    warp_click (draft, hot, mods & GDK_ALT_MASK);
                    if (hot.handle == warp_handle::path)
                      selected.clear ();
                  }
                else
                  {
                    const bool remove = selected.contains (hot.index);
                    if (!(mods & GDK_SHIFT_MASK))
                      selected.clear ();
                    if (hot.handle == warp_handle::knot)
                      {
                        if (remove)
                          selected.erase (hot.index);
                        else
                          selected.insert (hot.index);
                      }
                  }
              }
            if (dirty
                && (mode == tool::point || hot.handle == warp_handle::strength
                    || hot.handle == warp_handle::radius))
              {
                const auto &n = mode == tool::point ? draft.nodes.back ()
                                                    : draft.nodes[hot.index];
                if (hot.handle == warp_handle::radius)
                  radius_px = size * std::abs (n.radius);
                else
                  {
                    strength_px = size * std::abs (n.strength);
                    phi = std::arg (n.strength);
                  }
                remember ();
              }
            commit (point->before);
          }
      }
    if (bound)
      sync ();
    return true;
  }

  void
  secondary (pointer_sample p, const canvas_frame &f)
  {
    const auto point = position (p, f);
    if (!point)
      return;
    if (creating ())
      {
        if (draft.nodes.size () > saved.nodes.size () + 1)
          {
            draft.nodes.pop_back ();
            commit (point->before);
          }
        else
          choose (tool::edit);
        return;
      }
    const auto hit = point->hit;
    if (hit.handle == warp_handle::none)
      {
        choose (tool::off);
        return;
      }
    warp_delete (draft, hit);
    selected.clear ();
    hot = {};
    commit (point->before);
  }

  bool
  scroll (pointer_sample p, double dy, const canvas_frame &f)
  {
    if (!creating () || pressed || !dy)
      return false;
    const auto q = position (p, f);
    if (!q)
      return false;
    preview (q->point);
    if (context.preferences && context.preferences->get (masks::scroll_down))
      dy = -dy;
    const float factor = dy < 0 ? 1 / .97f : .97f;
    auto &n = draft.nodes.back ();
    if (p.modifiers & GDK_CONTROL_MASK)
      phi = std::remainder (phi + (dy < 0 ? 1 : -1) * pi / 20, 2 * pi);
    else if (p.modifiers & GDK_SHIFT_MASK)
      strength_px = std::max (.0001, strength_px * factor);
    else
      {
        radius_px = std::max (10., radius_px * factor);
        strength_px = std::max (10., strength_px * factor);
        n.radius = float (std::max (10., radius_px * factor) / size);
      }
    n.strength = std::polar (float (strength_px / size), float (phi));
    remember ();
    claim->redraw ();
    return true;
  }

  void
  overlay (GtkSnapshot *snapshot, const canvas_frame &f)
  {
    if (draft.nodes.empty ())
      return;
    const auto &m = f.map;
    const auto view = projection (f);
    if (!view)
      return;
    const auto shown
        = _shown (drawing () && view->current
                      ? draft
                      : saved.in (control_space::input, view->before),
                  view->after);
    const auto first = m.forward ({ 0, 0 });
    const float w = m.bounds.width * m.scale, h = m.bounds.height * m.scale;
    const auto area
        = GRAPHENE_RECT_INIT (float (m.origin.x), float (m.origin.y), w, h);
    auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
    cairo_translate (cr, first.x, first.y);
    cairo_scale (cr, m.scale, m.scale);
    _paint (cr, shown, selected, hot, mode,
            (!pressed || hot.handle == warp_handle::strength) && !creating (),
            m.scale);
    cairo_destroy (cr);
  }

  void
  take ()
  {
    if (!context.take_canvas)
      {
        mode = tool::off;
        return;
      }
    const auto call = [weak = weak_from_this ()] (auto run)
      {
        return [weak, run] (auto &&...args)
          {
            using result
                = decltype (run (std::declval<controls &> (), args...));
            if (auto s = weak.lock ();
                s && s->bound && s->context.find (s->id))
              return run (*s, args...);
            return result ();
          };
      };
    claim = context.take_canvas (
        { .drag
          = call ([] (controls &s, drag_phase phase, pointer_sample p,
                      const canvas_frame &f) { return s.drag (phase, p, f); }),
          .hover = call (
              [] (controls &s, std::optional<pointer_sample> p,
                  const canvas_frame &f)
                {
                  s.refresh ();
                  if (p && f.original && !s.pressed)
                    {
                      const auto q = s.position (*p, f);
                      if (!q)
                        s.hot = {};
                      else if (s.creating ())
                        s.preview (q->point);
                      else
                        s.hot = q->hit;
                    }
                  else
                    s.hot = {};
                  if (s.claim)
                    {
                      if (p)
                        s.claim->hint (_hint (s.mode, s.hot.handle));
                      s.claim->redraw ();
                    }
                }),
          .scroll = call ([] (controls &s, pointer_sample p, double, double dy,
                              const canvas_frame &f)
                            { return f.original && s.scroll (p, dy, f); }),
          .secondary = call (
              [] (controls &s, pointer_sample p, const canvas_frame &f)
                {
                  s.refresh ();
                  if (f.original)
                    s.secondary (p, f);
                }),
          .overlay
          = call ([] (controls &s, GtkSnapshot *snap, const canvas_frame &f)
                    { s.overlay (snap, f); }),
          .key = call (
              [] (controls &s, tool_key key)
                {
                  if (key != tool_key::cancel || !s.creating ())
                    return false;
                  s.choose (tool::edit);
                  return true;
                }),
          .view = call (
              [] (controls &s, render_options &options)
                {
                  const auto image
                      = checked (s.context.editor.with_instance (s.id));
                  unframe (options, *image, s.id);
                  options.unframed.erase (s.id);
                }),
          .ended = call ([] (controls &s) { s.choose (tool::off); }) });
    if (!claim || !claim->active ())
      mode = tool::off;
  }
  void
  toggle (tool target, bool multiple)
  {
    if (!bound || !context.find (id))
      return;
    refresh ();
    if (creating () && draft.nodes.size () > saved.nodes.size () + 1)
      {
        sync ();
        return;
      }
    choose (mode == target ? tool::off : target, multiple);
  }
};
}

panel_content
liquify_panel (const panel_context &context, instance_id id)
{
  auto state = std::make_shared<controls> (context, id);
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_append (GTK_BOX (box), row);
  gtk_widget_set_margin_start (row, 9);
  gtk_box_append (GTK_BOX (row), gtk_label_new (_ ("warps|nodes count:")));
  state->count = GTK_LABEL (gtk_label_new (nullptr));
  gtk_box_append (GTK_BOX (row), GTK_WIDGET (state->count));
  gtk_widget_set_tooltip_markup (
      row, _ ("use a tool to add warps\n<b>remove a warp</b>: right-click"));
  auto *tools = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1);
  gtk_widget_set_halign (tools, GTK_ALIGN_END);
  gtk_box_append (GTK_BOX (box), tools);
  gtk_widget_set_margin_end (tools, 6);
  const std::array labels{ _ ("draw points"), _ ("draw lines"),
                           _ ("draw curves"),
                           _ ("edit, add and delete nodes") };
  const std::array hints{
    _ ("draw points\nctrl+click to draw multiple points"),
    _ ("draw lines\nctrl+click to draw multiple lines"),
    _ ("draw curves\nctrl+click to draw multiple curves"),
    _ ("edit, add and delete nodes\nctrl+click to change a node or warp type, "
       "or insert a node on a path\nctrl+alt+click to switch between line and "
       "curve\nright-click to delete a node or path")
  };
  for (std::size_t i = 0; i < labels.size (); ++i)
    {
      const auto mode = tool (i);
      auto *button = state->buttons[i] = gtk_toggle_button_new ();
      gtk_box_append (GTK_BOX (tools), button);
      gtk_widget_add_css_class (button, "flat");
      gtk_widget_add_css_class (button, "image-button");
      gtk_widget_set_tooltip_text (button, hints[i]);
      gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL, labels[i],
                                      -1);
      auto *icon = gtk_drawing_area_new ();
      gtk_widget_set_size_request (icon, 16, 16);
      gtk_button_set_child (GTK_BUTTON (button), icon);
      gtk::draw (GTK_DRAWING_AREA (icon),
                 [mode] (GtkDrawingArea *a, cairo_t *cr, int w, int h)
                   {
                     _icon (cr, mode, w, h,
                            (gtk_widget_get_state_flags (
                                 gtk_widget_get_parent (GTK_WIDGET (a)))
                             & GTK_STATE_FLAG_CHECKED)
                                != 0);
                   });
      bind_input (button,
                  { .capture = true,
                    .press
                    = [weak = state->weak_from_this ()] (pointer_sample p)
                      {
                        if (auto s = weak.lock ())
                          s->continuous = p.modifiers & GDK_CONTROL_MASK;
                        return false;
                      } });
      state->links.push_back (gtk::connect (
          button, "clicked",
          [weak = state->weak_from_this (), mode]
            {
              if (auto s = weak.lock ())
                s->toggle (mode, std::exchange (s->continuous, false));
            }));
    }
  state->links.push_back (gtk::connect (box, "unmap",
                                        [weak = state->weak_from_this ()]
                                          {
                                            if (auto s = weak.lock ())
                                              s->choose (tool::off);
                                          }));
  state->sync ();
  return { .widget = box,
           .unbind =
               [state]
             {
               state->bound = false;
               state->claim.reset ();
               state->links.clear ();
               for (auto *button : state->buttons)
                 unbind_input (button);
             },
           .refresh = [state] (const instance &) { state->refresh (); },
           .primary = state->buttons.front (),
           .reset = [state] { state->choose (tool::off); } };
}
}
