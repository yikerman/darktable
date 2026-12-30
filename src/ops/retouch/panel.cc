/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/settings.h"
#include "ops/retouch/tool.h"
#include "runtime/device.h"
#include "runtime/point.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/masks/options.hpp"
#include "ui/masks/outline.hpp"
#include "ui/masks/resize.hpp"
#include "ui/masks/shape_tool.hpp"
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

// the preference numbers start at one, while saved strokes start at zero
const setting<int> default_algorithm{
  "plugins/darkroom/retouch",
  "default_algo",
  N_ ("default algorithm for the retouch module"),
  2,
  1,
  4
};

const setting<double> brush_size{
  "plugins/darkroom/spots", "brush_border", "", .05, .00005, .5
};
const setting<double> brush_hardness{
  "plugins/darkroom/spots", "brush_hardness", "", .66, .0005, 1
};

// retouch glyphs use the unit square from src/dtgtk/paint.c at 568e41788a
cairo_t *
_glyph (const paint_context &ctx)
{
  auto *cr = ctx.cr;
  const double d = std::min (ctx.width, ctx.height) - 1.;
  cairo_translate (cr, (ctx.width - d) / 2, (ctx.height - d) / 2);
  cairo_scale (cr, d, d);
  cairo_set_line_width (cr, .07);
  return cr;
}

void
_drawing (const paint_context &ctx, retouch_drawing kind)
{
  auto *cr = _glyph (ctx);
  switch (kind)
    {
    case retouch_drawing::circle:
    case retouch_drawing::ellipse:
      cairo_translate (cr, .5, .5);
      if (kind == retouch_drawing::ellipse)
        cairo_scale (cr, .707, 1);
      cairo_arc (cr, 0, 0, .45, 0, 2 * G_PI);
      break;
    case retouch_drawing::path:
      cairo_move_to (cr, .1, .9);
      cairo_curve_to (cr, .1, .5, .9, .6, .9, .1);
      cairo_move_to (cr, .5, .5);
      cairo_line_to (cr, .3, .1);
      break;
    case retouch_drawing::brush:
      cairo_move_to (cr, .35, .7);
      cairo_line_to (cr, .98, 0);
      cairo_line_to (cr, .5, .8);
      cairo_fill (cr);
      cairo_move_to (cr, 0, 1);
      cairo_curve_to (cr, .14, .9, .14, .65, .35, .75);
      cairo_curve_to (cr, .52, .94, .24, 1, 0, 1);
      break;
    }
  cairo_stroke (cr);
}

void
_algorithm (const paint_context &ctx, repair kind)
{
  auto *cr = _glyph (ctx);
  switch (kind)
    {
    case repair::clone:
      cairo_arc (cr, .65, .35, .34, 0, 2 * G_PI);
      cairo_new_sub_path (cr);
      cairo_arc (cr, .35, .65, .34, 0, 2 * G_PI);
      break;
    case repair::heal:
      cairo_rectangle (cr, 0, 0, 1, 1);
      cairo_rectangle (cr, .35, .1, .3, .8);
      for (double x : { .1, .65 })
        cairo_rectangle (cr, x, .35, .25, .3);
      cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
      cairo_fill (cr);
      return;
    case repair::fill:
      cairo_rectangle (cr, .2, .4, .6, .5);
      cairo_fill (cr);
      cairo_move_to (cr, .1, .1);
      cairo_line_to (cr, .2, .1);
      cairo_line_to (cr, .2, .9);
      cairo_line_to (cr, .8, .9);
      cairo_line_to (cr, .8, .1);
      cairo_line_to (cr, .9, .1);
      break;
    case repair::blur:
      cairo_move_to (cr, .5, .05);
      cairo_arc (cr, .5, .65, .3, -.2 * G_PI, 1.2 * G_PI);
      cairo_close_path (cr);
      cairo_new_sub_path (cr);
      cairo_arc (cr, .5, .65, .13, .65 * G_PI, 1.2 * G_PI);
      break;
    }
  cairo_stroke (cr);
}

GtkWidget *
_row (GtkWidget *box)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_box_append (GTK_BOX (box), row);
  return row;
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
  const auto out = on_host (
      [&] (device_chain &chain)
        { return lab_to_rgb (chain, rgb_to_lab (chain, pixel, from), to); });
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

  struct handle_drag
  {
    retouch_settings base;
    pixel_rect domain;
    std::size_t selected;
    masks::handle handle;
    mask_point start;
    GdkModifierType mods;

    std::optional<retouch_settings>
    update (mask_point end, float, bool) const
    {
      auto result = base;
      masks::drag (result.strokes[selected].shape, handle, domain, start, end,
                   mods);
      return result;
    }
    std::size_t
    index () const
    {
      return selected;
    }
  };
  panel_context context;
  instance_id id;
  valid_edit input = context.editor.accepted ();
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
  using interaction = std::variant<retouch_gesture, handle_drag>;
  std::optional<interaction> motion{};
  std::optional<retouch_pick> picking{};
  stroke path{};
  masks::path_resize resizing;
  std::optional<gesture> token{};
  bool attached = true, updating = false;

  GtkWidget *heading, *count, *bar, *current, *edit;
  gtk::source confirmation{};
  std::array<GtkWidget *, 4> drawings, algorithms;
  GtkWidget *isolated, *covered, *suppressed, *cut_button, *paste_button;
  GtkWidget *preview, *range, *measured;
  GtkWidget *proportional, *shape, *list_tools, *opacity, *blur, *blur_type,
      *radius, *fill, *fill_mode, *color, *swatch, *brightness;
  GdkRGBA shown{};

  retoucher (const panel_context &context, instance_id id)
      : context (context), id (id)
  {
    restore_algorithm ();
  }

  void
  restore_algorithm ()
  {
    next.values.algorithm = repair (
        (context.preferences ? context.preferences->get (default_algorithm)
                             : default_algorithm.initial)
        - 1);
  }

  const instance *
  item () const
  {
    return context.find (id);
  }
  retouch_settings
  values () const
  {
    return present (context.find<retouch_settings> (id));
  }

  // the selection, unless its shape or the instance has gone. an undo applies
  // before its event reaches the panel
  std::optional<std::size_t>
  chosen () const
  {
    const auto now = context.find<retouch_settings> (id);
    return now && selected && *selected < now->strokes.size ()
                   && now->strokes[*selected].layer == layer
               ? selected
               : std::nullopt;
  }

  bool
  send (retouch_settings v)
  {
    return context.actions.send (context.editor.id (),
                                 replace_settings{ id, std::move (v), token })
           != action_result::rejected;
  }

  void
  finish (bool cancel)
  {
    resizing.cancel ();
    picking.reset ();
    if (cancel)
      path = {};
    motion.reset ();
    if (const auto ending = std::exchange (token, {}))
      context.actions.send (context.editor.id (), end_drag{ *ending, cancel });
  }

  void
  added (const retouch_gesture &drawing)
  {
    drawing.remember_source (next);
    if (!repeat)
      {
        set_tool (mode::edit);
        selected = drawing.index ();
        sync ();
      }
  }

  void
  close_path (pixel_rect bounds)
  {
    if (path.knots.size () < 3)
      return set_tool (mode::edit);
    retouch_gesture drawing (values (), bounds, next,
                             path.knots.front ().point);
    if (auto v = drawing.close_path (std::exchange (path, {}));
        v && send (std::move (*v)))
      added (drawing);
    claim->redraw ();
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
          .secondary =
              [weak] (pointer_sample p, const canvas_frame &f)
            {
              if (const auto s = weak.lock ())
                s->secondary (p, f);
            },
          .overlay =
              [weak] (GtkSnapshot *snapshot, const canvas_frame &f)
            {
              if (const auto s = weak.lock ())
                s->overlay (snapshot, f);
            },
          .key = with (false,
                       [] (retoucher &s, tool_key key)
                         {
                           if (key == tool_key::cancel && s.resizing.busy ())
                             {
                               s.resizing.cancel ();
                               return true;
                             }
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
            },
          .finish_pen_stroke
          = with (false, [] (retoucher &s) { return s.brushing (); }) });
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

  bool
  brushing () const
  {
    return tool == mode::draw && next.kind == retouch_drawing::brush;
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
    if (brushing () && context.preferences)
      {
        auto &tip = next.tip;
        masks::read_brush_settings (tip, *context.preferences);
        tip.radius = context.preferences->get (brush_size);
        tip.hardness = context.preferences->get (brush_hardness);
      }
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
    resizing.cancel ();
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
    const auto image = context.editor.with_instance (id);
    if (!image)
      return;
    unframe (options, **image, id);
    const auto *entry = item ();
    if (!entry->enabled || !(isolate || coverage || suppress))
      return;
    retouch_view shown{ layer, isolate, coverage, suppress };
    if (!automatic)
      shown.levels.assign (levels.begin (), levels.end ());
    options.view = view_of<retouch_settings> (id, shown);
    // later operations expect a photograph, not one of its scales
    if (isolate && layer)
      options.through = id;
  }

  // picks and clicked paths span more than one editor gesture
  void
  sync_input (const instance &entry)
  {
    const auto live = context.editor.accepted ();
    if (input == live)
      return;
    if (!same_control_input (input, live, entry))
      {
        path = {};
        picking.reset ();
        next.source = {};
      }
    input = live;
  }

  std::optional<masks::coordinates>
  editable (const canvas_frame &f)
  {
    auto shown = project_control (f, context, id);
    if (shown && same_control_input (f, context.editor, id))
      {
        sync_input (*item ());
        return masks::coordinates{ std::move (*shown), f.map };
      }
    if (motion || picking || !path.knots.empty ())
      {
        finish (true);
        claim->redraw ();
      }
    return {};
  }

  std::optional<retouch_hit>
  hit (const pointer_sample &p, const canvas_frame &f) const
  {
    const auto shown = project_control (f, context, id);
    if (!shown)
      return {};
    return hit_stroke (values (), layer, shown->bounds,
                       shown->normalize (f.map.reverse ({ p.x, p.y })));
  }

  void
  secondary (const pointer_sample &p, const canvas_frame &f)
  {
    const auto view = editable (f);
    if (!view)
      return;
    if (tool == mode::draw && copies (next.values))
      return close_path (view->stage.bounds);
    const auto selected = chosen ();
    if (motion || tool != mode::edit || !selected)
      return;
    auto v = values ();
    auto &shape = v.strokes[*selected].shape;
    const auto hit = masks::locate (shape, *view, { p.x, p.y });
    if (!hit)
      return;
    resizing.cancel ();
    if (auto *s = std::get_if<stroke> (&shape); s && masks::erase (*s, *hit))
      send (std::move (v));
    else if (hit->part == masks::grip::body)
      remove ();
  }

  std::optional<interaction>
  begin (retouch_settings base, const pointer_sample &p,
         const masks::coordinates &view)
  {
    const auto at = view.normalize ({ p.x, p.y });
    const auto bounds = view.stage.bounds;
    if (tool == mode::draw)
      {
        if (at.x < 0 || at.y < 0 || at.x >= 1 || at.y >= 1)
          return {};
        next.values.layer = layer;
        return retouch_gesture{ std::move (base), bounds, next, at };
      }

    if (const auto index = chosen ())
      {
        auto &shape = base.strokes[*index].shape;
        if (const auto grip = masks::locate (shape, view, { p.x, p.y });
            grip && grip->part != masks::grip::body)
          {
            const auto handle = masks::press (shape, *grip, at, p.modifiers);
            if (handle.part != masks::grip::segment)
              return handle_drag{ std::move (base), bounds, *index,
                                  handle,           at,     p.modifiers };
          }
      }
    const auto found = hit_stroke (base, layer, bounds, at);
    selected = found ? std::optional (found->index) : std::nullopt;
    if (selected)
      next.values.algorithm = base.strokes[*selected].algorithm;
    sync ();
    claim->redraw ();
    if (!found)
      return {};
    const auto turning = p.modifiers & GDK_CONTROL_MASK;
    return retouch_gesture{ std::move (base), bounds, *found, at,
                            !turning ? retouch_motion::move
                            : p.modifiers & GDK_SHIFT_MASK
                                ? retouch_motion::turn_both
                                : retouch_motion::turn };
  }

  bool
  drag (drag_phase phase, const pointer_sample &p, const canvas_frame &f)
  {
    if (phase == drag_phase::cancel)
      {
        if (brushing () && claim && claim->active ())
          set_tool (mode::edit);
        else
          finish (true);
        return true;
      }
    const auto view = editable (f);
    if (!view)
      return phase != drag_phase::begin;
    if (!path.knots.empty ())
      {
        if (phase == drag_phase::begin)
          {
            const auto first = view->project (path.knots.front ().point);
            if (path.knots.size () >= 3
                && std::hypot (first.x - p.x, first.y - p.y) < 8)
              close_path (view->stage.bounds);
            else
              next.add_vertex (path, view->normalize ({ p.x, p.y }));
            claim->redraw ();
          }
        return true;
      }
    if (phase == drag_phase::begin)
      {
        resizing.cancel ();
        const auto fixed = p.modifiers == (GDK_SHIFT_MASK | GDK_CONTROL_MASK);
        if (tool == mode::draw && copies (next.values)
            && (fixed || p.modifiers == GDK_SHIFT_MASK))
          {
            picking = retouch_pick{ view->normalize ({ p.x, p.y }), fixed };
            return true;
          }
        motion = begin (values (), p, *view);
        if (!motion)
          return false;
        token = context.actions.begin (context.editor.id (), id);
        if (!token)
          {
            motion.reset ();
            return false;
          }
      }
    if (picking)
      {
        if (phase == drag_phase::end)
          {
            next.source = *picking;
            picking.reset ();
            claim->redraw ();
          }
        return true;
      }
    if (!motion || !token || context.editor.dragging () != token)
      {
        finish (true);
        return true;
      }
    const bool release = phase == drag_phase::end;
    if (!release || brushing () || p.pressure > 0)
      {
        const auto end = view->normalize ({ p.x, p.y });
        if (auto v = std::visit (
                [&] (auto &drag)
                  { return drag.update (end, p.pressure, release); }, *motion))
          send (std::move (*v));
      }
    // a listener of the last change can have ended it
    if (phase == drag_phase::end && motion)
      {
        auto ended = std::move (*motion);
        finish (false);
        if (tool == mode::draw && item ())
          {
            const auto &drawing = std::get<retouch_gesture> (ended);
            if (next.kind == retouch_drawing::path && copies (next.values)
                && drawing.points ().knots.size () == 1)
              path = drawing.points ();
            else if (drawing.index () < values ().strokes.size ())
              added (drawing);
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
    if (!dy || !item () || (motion && !brushing ()))
      return motion.has_value ();
    if (context.preferences && context.preferences->get (masks::scroll_down))
      dy = -dy;
    const float factor = std::pow (1.05f, float (-dy));
    const bool control = p.modifiers & GDK_CONTROL_MASK,
               shift = p.modifiers & GDK_SHIFT_MASK;
    if (tool == mode::draw)
      {
        if (motion && !editable (f))
          return true;
        if (control)
          {
            auto &v = next.values.opacity;
            v = std::clamp (v - .05f * float (dy), 0.f, 1.f);
          }
        else if (brushing ())
          {
            next.tip.adjust (shift, dy < 0);
            if (context.preferences)
              {
                context.preferences->set (brush_size, next.tip.radius);
                context.preferences->set (brush_hardness, next.tip.hardness);
              }
          }
        else if (shift && next.kind == retouch_drawing::path
                 && copies (next.values))
          next.path_border
              = std::clamp (next.path_border * factor, .0005f, .5f);
        else if (!shift)
          next.radius = std::clamp (next.radius * factor, .0005f, .5f);
        else
          next.border = std::clamp (next.border * factor, .0005f, .5f);
        if (motion)
          if (auto v = std::get<retouch_gesture> (*motion).adjust_brush (next))
            send (std::move (*v));
        claim->redraw ();
        sync ();
        return true;
      }
    const auto view = editable (f);
    if (!view)
      return false;
    auto v = values ();
    const auto domain = view->stage.bounds;
    const auto found
        = hit_stroke (v, layer, domain, view->normalize ({ p.x, p.y }));
    if (!found)
      return false;
    auto &s = v.strokes[found->index];
    selected = found->index;
    auto *path = std::get_if<stroke> (&s.shape);
    if (path && path->closed && !control && !shift)
      {
        if (!context.workers || context.editor.dragging ())
          return false;
        const auto options = masks::resize_options::read (context.preferences);
        resizing.request (*context.workers, *selected, *path, domain, options,
                          dy < 0 ? options.step : -options.step, true,
                          [weak = weak_from_this (), index = *selected,
                           doc = context.editor.current ()] (
                              const std::optional<stroke> &next)
                            {
                              const auto self = weak.lock ();
                              if (!next || !self || !self->attached
                                  || self->chosen () != index
                                  || self->context.editor.current () != doc
                                  || self->context.editor.dragging ())
                                return false;
                              auto v = self->values ();
                              v.strokes[index].shape = *next;
                              return self->send (std::move (v));
                            });
        return true;
      }
    resizing.cancel ();
    if (shift && path && path->closed)
      {
        if (control)
          masks::scale_path (*path, std::pow (.97, dy));
        else
          masks::softness (s.shape, std::pow (.97, dy));
      }
    else if (control && shift)
      turn_stroke (s, domain, float (-dy * std::numbers::pi / 36));
    else if (control)
      s.opacity = std::clamp (s.opacity - .05f * float (dy), 0.f, 1.f);
    else if (shift)
      soften_stroke (s, factor);
    else
      resize_stroke (s, domain, factor);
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
    const auto shown = project_control (f, context, id);
    const auto *entry = item ();
    if (!shown || !entry)
      return;
    const bool compatible = same_control_input (f, context.editor, id);
    if (motion && !compatible)
      {
        entry = find_instance (*context.editor.accepted (), id);
        if (!entry)
          return;
      }
    const auto top
        = f.map.forward ({ f.map.bounds.x - .5, f.map.bounds.y - .5 });
    const auto end
        = f.map.forward ({ f.map.bounds.x + f.map.bounds.width - .5,
                           f.map.bounds.y + f.map.bounds.height - .5 });
    const auto area
        = GRAPHENE_RECT_INIT (float (top.x), float (top.y),
                              float (end.x - top.x), float (end.y - top.y));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
    const auto draw
        = [&] (const retouch_stroke &s, double strength, bool pending)
      {
        const auto &outline = s.shape;
        if (pending)
          masks::paint_brush (cr, std::get<stroke> (outline),
                              { *shown, f.map });
        else
          {
            trace_shape (cr, outline, *shown, f.map);
            paint_trace (cr, strength);
          }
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
            shown->forward (shape_center (outline, shown->bounds)));
        cairo_move_to (cr, a.x, a.y);
        cairo_line_to (cr, b.x, b.y);
        paint_trace (cr, strength / 2);
        cairo_set_dash (cr, nullptr, 0, 0);
      };
    const auto strokes = entry->params.as<retouch_settings> ().strokes;
    for (std::size_t i = 0; i < strokes.size (); ++i)
      if (strokes[i].layer == layer)
        draw (strokes[i],
              i == selected || i == hovered || tool == mode::draw ? 1 : .5,
              compatible && brushing () && motion
                  && i == std::get<retouch_gesture> (*motion).index ());
    if (tool == mode::edit)
      if (const auto index = chosen ())
        masks::paint_handles (cr, strokes[*index].shape, { *shown, f.map },
                              pointer);
    if (compatible && !path.knots.empty ())
      {
        const masks::coordinates view{ *shown, f.map };
        for (const auto &k : path.knots)
          {
            auto pt = view.project (k.point);
            cairo_line_to (cr, pt.x, pt.y);
          }
        if (pointer)
          cairo_line_to (cr, pointer->x, pointer->y);
        paint_trace (cr);
        masks::paint_handles (cr, path, view, pointer);
      }
    if (compatible && tool == mode::draw && !motion && pointer)
      {
        const auto at = shown->normalize (f.map.reverse (*pointer));
        if (next.kind == retouch_drawing::path && copies (next.values))
          {
            const auto delta = next.offset (
                path.knots.empty () ? at : path.knots.front ().point);
            const auto p = f.map.forward (
                shown->forward (mask_point{ at.x + delta.x, at.y + delta.y }));
            cairo_move_to (cr, p.x - 3.5, p.y);
            cairo_line_to (cr, p.x + 3.5, p.y);
            cairo_move_to (cr, p.x, p.y - 3.5);
            cairo_line_to (cr, p.x, p.y + 3.5);
            paint_trace (cr);
          }
        else
          {
            auto cursor = next;
            cursor.tip.pressure = masks::pressure_mode::off;
            if (auto preview
                = retouch_gesture ({}, shown->bounds, cursor, at).update (at))
              draw (preview->strokes[0], 1, brushing ());
          }
      }
    cairo_destroy (cr);
  }

  // what the controls below the list refer to
  retouch_stroke
  subject () const
  {
    const auto index = chosen ();
    return index ? values ().strokes[*index] : next.values;
  }

  // a control changes the selected shape and those drawn later
  void
  change (auto update)
  {
    if (!attached || !item ())
      return;
    update (next.values);
    const auto index = chosen ();
    if (!index)
      return sync ();
    auto v = values ();
    update (v.strokes[*index]);
    send (std::move (v));
  }

  bauhaus::change
  slide (float retouch_stroke::*key, double scale = 1)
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
          s->change ([&] (auto &stroke)
                       { stroke.*key = float (value / scale); });
        else
          s->finish (phase == drag_phase::cancel);
      };
  }

  void
  set_algorithm (int n, GdkModifierType modifiers = {})
  {
    if (!attached || !item ())
      return;
    if (modifiers == GDK_CONTROL_MASK && chosen ())
      {
        // a change of algorithm must preserve whether the shape has a source
        if (copies (subject ())
            == copies (retouch_stroke{ .algorithm = repair (n) }))
          change ([n] (auto &s) { s.algorithm = repair (n); });
      }
    else
      next.values.algorithm = repair (n);
    if (modifiers == GDK_SHIFT_MASK && context.preferences)
      {
        context.preferences->set (default_algorithm, n + 1);
        g_autofree char *message = g_strdup_printf (
            _ ("default tool changed to %s"), _ (algorithm_names[n]));
        gtk_label_set_text (GTK_LABEL (heading), message);
        confirmation = gtk::after (2000,
                                   [this]
                                     {
                                       gtk_label_set_text (
                                           GTK_LABEL (heading),
                                           C_ ("section", "retouch tools"));
                                     });
      }
    sync ();
    if (claim)
      claim->redraw ();
  }

  void
  apply_color (rgb v)
  {
    change (
        [&] (auto &s)
          {
            s.colored = true;
            s.color = v;
          });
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
    action (v.strokes);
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
            move_shape (copy.shape, .02f, .02f);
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
              if (list[i].layer == layer)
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
                if (s.layer == *from)
                  s.layer = layer;
            });
  }

  void
  draw_bar (const paint_context &ctx) const
  {
    if (!attached || !item ())
      return;
    const auto p = values ();
    const int scales = p.scales, merge = p.merge;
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
        if (std::ranges::any_of (p.strokes,
                                 [i] (const auto &s) { return s.layer == i; }))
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
    sync_input (*entry);
    updating = true;
    const auto strokes = values ().strokes;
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
        press (algorithms[i], next.values.algorithm == repair (i));
      }
    press (isolated, isolate);
    press (covered, coverage);
    press (suppressed, suppress);
    press (cut_button, cut.has_value ());
    gtk_widget_set_sensitive (
        cut_button,
        cut
            || std::ranges::any_of (strokes, [&] (const auto &s)
                                      { return s.layer == layer; }));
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
    const auto s = subject ();
    const int algorithm = int (s.algorithm);
    text (shape, std::string (_ ("shape selected:")) + " "
                     + (selected ? std::string (_ (algorithm_names[algorithm]))
                                       + " " + std::to_string (*selected + 1)
                                 : _ ("none")));
    gtk_widget_set_visible (list_tools, selected.has_value ());
    gtk_widget_set_visible (opacity, selected.has_value ());
    const auto *e = selected ? std::get_if<ellipse> (&s.shape) : nullptr;
    gtk_widget_set_visible (proportional, e != nullptr);
    press (proportional, e && e->proportional);
    bauhaus::set_value (opacity, 100 * s.opacity);
    gtk_widget_set_visible (blur, algorithm == int (repair::blur));
    bauhaus::set_choice (blur_type, int (s.bilateral));
    bauhaus::set_value (radius, s.radius);
    gtk_widget_set_visible (fill, algorithm == int (repair::fill));
    const int kind = s.colored;
    bauhaus::set_choice (fill_mode, kind);
    gtk_widget_set_visible (color, kind == 1);
    bauhaus::set_value (brightness, 100. * s.brightness);
    shown = _displayed (s.color, context.editor.current ()->working);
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
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 1);
  gtk_box_prepend (GTK_BOX (root), box);
  const auto label = [] (GtkWidget *parent)
    {
      auto *w = gtk_label_new (nullptr);
      gtk_label_set_xalign (GTK_LABEL (w), 0);
      gtk_label_set_ellipsize (GTK_LABEL (w), PANGO_ELLIPSIZE_END);
      gtk_widget_set_hexpand (w, true);
      gtk_box_append (GTK_BOX (parent), w);
      return w;
    };
  const auto button
      = [weak] (GtkWidget *parent, const char *name, const char *icon,
                const char *tooltip, auto action)
    {
      auto *w = gtk_button_new_from_icon_name (icon);
      gtk_accessible_update_property (GTK_ACCESSIBLE (w),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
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
  const auto toggle
      = [weak] (GtkWidget *parent, const char *name, const char *tooltip,
                auto action, painter draw = {})
    {
      auto *w = draw ? toggle_button (name, std::move (draw))
                     : gtk_toggle_button_new_with_label (name);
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

  const auto section = [&] (GtkWidget *parent, const char *text)
    {
      auto *title = label (parent);
      gtk_label_set_xalign (GTK_LABEL (title), .5);
      gtk_label_set_text (GTK_LABEL (title), text);
      gtk_box_append (GTK_BOX (parent),
                      gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
      return title;
    };
  heading = section (box, C_ ("section", "retouch tools"));
  auto *row = _row (box);
  count = label (row);
  gtk_widget_set_tooltip_text (count,
                               _ ("to add a shape select an algorithm and a "
                                  "shape type and click on the image.\n"
                                  "shapes are added to the current scale"));
  const char *add[]{ _ ("add circle"), _ ("add ellipse"), _ ("add path"),
                     _ ("add brush") };
  for (int i = 0; i < 4; ++i)
    drawings[i] = toggle (
        row, _ (drawing_names[i]), add[i],
        [i] (retoucher &s, bool on)
          {
            s.repeat = masks::continuous_drawing (s.drawings[i]);
            s.next.kind = retouch_drawing (i);
            s.set_tool (on ? mode::draw : mode::edit);
          },
        [i] (const paint_context &ctx)
          { _drawing (ctx, retouch_drawing (i)); });
  edit = toggle (
      row, _ ("edit"), _ ("show and edit shapes on the current scale"),
      [] (retoucher &s, bool on) { s.set_tool (on ? mode::edit : mode::off); },
      [] (const paint_context &ctx)
        {
          auto *cr = _glyph (ctx);
          const std::array dash{ .2, .2 };
          cairo_set_dash (cr, dash.data (), dash.size (), 0);
          cairo_arc (cr, .75, .75, .75, 2.8, 1.5 * G_PI);
          cairo_stroke (cr);
          cairo_move_to (cr, .4, .1);
          for (auto [x, y] :
               std::array<std::pair<double, double>, 6>{ { { .3, .8 },
                                                           { .55, .72 },
                                                           { .65, 1 },
                                                           { .75, .98 },
                                                           { .65, .68 },
                                                           { .9, .6 } } })
            cairo_line_to (cr, x, y);
          cairo_fill (cr);
        });
  row = _row (box);
  gtk_label_set_text (GTK_LABEL (label (row)), _ ("algorithms:"));
  const char *activate[]{ _ ("activate cloning tool"),
                          _ ("activate healing tool"),
                          _ ("activate blur tool"), _ ("activate fill tool") };
  for (const auto kind :
       { repair::heal, repair::clone, repair::fill, repair::blur })
    {
      const int i = int (kind);
      auto *w = algorithms[i] = toggle (
          row, _ (algorithm_names[i]),
          (std::string (activate[i]) + "\n"
           + _ ("ctrl+click to change tool for current form") + "\n"
           + _ ("shift+click to set the tool as default"))
              .c_str (),
          [i] (retoucher &s, bool) { s.set_algorithm (i); },
          [kind] (const paint_context &ctx) { _algorithm (ctx, kind); });
      bind_input (w, { .capture = true,
                       .press = [weak, i, w] (pointer_sample p)
                         {
                           if (p.modifiers != GDK_CONTROL_MASK
                               && p.modifiers != GDK_SHIFT_MASK)
                             return false;
                           if (const auto s = weak.lock ())
                             {
                               gtk_widget_grab_focus (w);
                               s->set_algorithm (i, p.modifiers);
                             }
                           return true;
                         } });
    }

  section (box, C_ ("section", "wavelet decompose"));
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
  isolated = toggle (
      row, _ ("scale"), _ ("display wavelet scale"),
      [] (retoucher &s, bool on) { s.toggle (s.isolate, on); },
      [] (const paint_context &ctx)
        {
          auto *cr = _glyph (ctx);
          cairo_rectangle (cr, 0, 0, 1, 1);
          cairo_stroke (cr);
          cairo_move_to (cr, .08, 1);
          cairo_curve_to (cr, .4, .05, .6, .05, 1, 1);
          cairo_fill (cr);
        });
  label (row);
  cut_button = toggle (
      row, _ ("cut"), _ ("cut shapes from current scale"),
      [] (retoucher &s, bool on)
        {
          s.cut = on ? std::optional (s.layer) : std::nullopt;
          s.sync ();
        },
      [] (const paint_context &ctx)
        {
          auto *cr = _glyph (ctx);
          for (int i = 0; i < 2; ++i)
            {
              cairo_move_to (cr, .01, .35);
              cairo_line_to (cr, .75, .6);
              cairo_new_sub_path (cr);
              cairo_arc (cr, .86, .6, .13, 0, 2 * G_PI);
              cairo_stroke (cr);
              cairo_rotate (cr, G_PI_2);
              cairo_scale (cr, 1, -1);
            }
        });
  paste_button = button (row, _ ("paste"), "go-down-symbolic",
                         _ ("paste cut shapes to current scale"),
                         [] (retoucher &s) { s.paste (); });
  label (row);
  suppressed = toggle (
      row, _ ("off"), _ ("temporarily switch off shapes"),
      [] (retoucher &s, bool on) { s.toggle (s.suppress, on); },
      [] (const paint_context &ctx)
        {
          auto *cr = _glyph (ctx);
          cairo_arc (cr, .5, .5, .16, 0, 2 * G_PI);
          cairo_fill (cr);
          if (ctx.state & GTK_STATE_FLAG_CHECKED)
            {
              cairo_move_to (cr, .1, .9);
              cairo_line_to (cr, .9, .1);
              cairo_stroke (cr);
            }
          cairo_translate (cr, .5, .5);
          cairo_scale (cr, 1, .55);
          cairo_arc (cr, 0, 0, .45, 0, 2 * G_PI);
          cairo_stroke (cr);
        });
  covered = toggle (
      row, _ ("masks"), _ ("display masks"),
      [] (retoucher &s, bool on)
        {
          if (on && s.context.may_display_mask
              && !s.context.may_display_mask (
                  s.id, _ ("cannot display masks when the blending mask is "
                           "displayed")))
            return s.sync ();
          s.toggle (s.coverage, on);
        },
      [] (const paint_context &ctx)
        {
          auto *cr = _glyph (ctx);
          cairo_rectangle (cr, 0, 0, 1, 1);
          cairo_arc (cr, .5, .5, .35, 0, 2 * G_PI);
          cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
          cairo_fill (cr);
        });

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
  section (box, C_ ("section", "shapes"));
  shape = label (box);
  gtk_widget_set_tooltip_text (shape, _ ("click on a shape to select it,\nto "
                                         "unselect click on an empty space"));
  list_tools = _row (box);
  gtk_box_set_homogeneous (GTK_BOX (list_tools), true);
  button (list_tools, _ ("delete"), "edit-delete-symbolic",
          _ ("delete this shape"), [] (retoucher &s) { s.remove (); });
  button (list_tools, _ ("duplicate"), "edit-copy-symbolic",
          _ ("duplicate this shape"), [] (retoucher &s) { s.duplicate (); });
  button (list_tools, _ ("up"), "go-up-symbolic", _ ("move up"),
          [] (retoucher &s) { s.shift (-1); });
  button (list_tools, _ ("down"), "go-down-symbolic", _ ("move down"),
          [] (retoucher &s) { s.shift (1); });
  opacity = bauhaus::slider (_ ("mask opacity"),
                             { 0, 100, 0, 100, 1, 0, 100, "%" }, 100,
                             slide (&retouch_stroke::opacity, 100));
  gtk_box_append (GTK_BOX (box), opacity);
  proportional = toggle (box, _ ("proportional border"),
                         _ ("scale the fade-out border with the shape"),
                         [] (retoucher &s, bool)
                           {
                             if (const auto index = s.chosen ())
                               {
                                 auto values = s.values ();
                                 if (auto *e = std::get_if<ellipse> (
                                         &values.strokes[*index].shape))
                                   {
                                     masks::toggle_border (*e);
                                     s.send (std::move (values));
                                   }
                               }
                           });

  const auto choose
      = [weak] (const char *name, std::vector<bauhaus::option> options,
                bool retouch_stroke::*key)
    {
      return bauhaus::chooser (name, options, 0,
                               [weak, key] (int n)
                                 {
                                   if (const auto s = weak.lock ();
                                       s && !s->updating)
                                     s->change ([&] (auto &stroke)
                                                  { stroke.*key = n == 1; });
                                 });
    };
  blur = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_append (GTK_BOX (box), blur);
  blur_type = choose (_ ("blur type"),
                      { { 0, _ ("gaussian") }, { 1, _ ("bilateral") } },
                      &retouch_stroke::bilateral);
  radius = bauhaus::slider (_ ("blur radius"),
                            { .1, 200, 0, 10, 2, .1, 200, N_ (" px") }, 10,
                            slide (&retouch_stroke::radius));
  gtk_box_append (GTK_BOX (blur), blur_type);
  gtk_box_append (GTK_BOX (blur), radius);

  fill = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_append (GTK_BOX (box), fill);
  fill_mode
      = choose (_ ("fill mode"), { { 0, _ ("erase") }, { 1, _ ("color") } },
                &retouch_stroke::colored);
  gtk_widget_set_tooltip_text (
      fill_mode, _ ("erase the detail or fills with chosen color"));
  gtk_box_append (GTK_BOX (fill), fill_mode);
  color = _row (fill);
  auto *dialog = gtk_color_dialog_new ();
  gtk_color_dialog_set_title (dialog, _ ("select fill color"));
  gtk_color_dialog_set_with_alpha (dialog, false);
  swatch = gtk_color_dialog_button_new (dialog);
  gtk_widget_set_hexpand (swatch, true);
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
  auto *picker = button (color, _ ("pick"), "color-select-symbolic",
                         _ ("pick fill color from image"),
                         [] (retoucher &s) { s.pick (); });
  gtk_widget_set_sensitive (picker, bool (context.pick));
  brightness = bauhaus::slider (_ ("brightness"),
                                { -100, 100, 0, 0, 2, -100, 100, "%" }, 0,
                                slide (&retouch_stroke::brightness, 100));
  gtk_box_append (GTK_BOX (fill), brightness);
  sync ();
}

void
retoucher::unbind ()
{
  for (auto *w : { opacity, radius, brightness })
    bauhaus::set_change (w, {});
  bauhaus::set_range_change (range, {});
  // a drag still ends on the canvas before the panel lets go
  claim.reset ();
  finish (true);
  attached = false;
  confirmation = {};
  unbind_input (bar);
  for (auto *w : algorithms)
    unbind_input (w);
}
}

panel_content
retouch_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto state = std::make_shared<retoucher> (context, id);
  state->build (panel.widget);
  panel.primary = state->edit;
  panel.reset = [state]
    {
      state->restore_algorithm ();
      state->sync ();
    };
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
