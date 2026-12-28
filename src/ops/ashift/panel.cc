/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "structure.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/guides.hpp"
#include "ui/gui/module_defaults.hpp"
#include "ui/gui/presets.hpp"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <glib/gi18n.h>
#include <ranges>
#include <utility>

namespace dt::ops
{
namespace
{
using s = ashift_settings;
using guides = std::vector<ashift_guide>;
enum class mode
{
  none,
  lines,
  quad,
  automatic
};
constexpr setting<bool> expanded{ "ashift", "expand_values", "", false };

constexpr setting<double> near_auto{ "ashift", "near_delta", "", 20, 4, 100 };
constexpr setting<double> near_draw{
  "ashift", "near_delta_draw", "", 5, 4, 100
};

struct fit_request
{
  ashift_axis axis;
  bool control, shift;
};

struct scan_request
{
  valid_edit edit;
  bool edges, detail;
};

struct motion
{
  pixel_point from, last;
  mask_point start;
  guides before;
  bool secondary, rectangle;
  int endpoint = -1, edge = -1;
  std::optional<s> adjusted{};
};

auto
_geometry_before (const edit &image, instance_id id)
{
  return image.stack
         | std::views::take_while ([id] (const instance &item)
                                     { return item.id != id; })
         | std::views::filter (
             [] (const instance &item)
               {
                 return item.enabled && operation (item.params.name).geometry;
               })
         | std::views::transform (&instance::params);
}

static double
_distance (pixel_point p, pixel_point a, pixel_point b)
{
  const double x = b.x - a.x, y = b.y - a.y, l = x * x + y * y;
  const double t
      = l ? std::clamp (((p.x - a.x) * x + (p.y - a.y) * y) / l, 0., 1.) : 0;
  return std::hypot (p.x - a.x - x * t, p.y - a.y - y * t);
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context c;
  instance_id id;
  bool bound = true;
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  GtkWidget *specific = nullptr;
  GtkWidget *message = gtk_label_new (nullptr);
  std::array<GtkWidget *, 3> toggles{}, fit_buttons{};
  GtkWidget *crop = nullptr, *lens = nullptr;
  GtkWidget *show = nullptr;
  guide_kind grid = guide_kind::thirds;
  std::vector<std::pair<GtkWidget *, float s::*>> sliders;
  std::optional<gesture> active;
  bool invalid = false, portrait = false;
  gtk::connections links;
  std::shared_ptr<canvas_claim> claim;
  std::optional<motion> drag;
  mode tool = mode::none;
  guides lines;
  std::optional<pixel_point> hover;
  double radius = 5;
  std::optional<valid_edit> detected;
  memory_budget::claim line_storage;
  std::function<void ()> analysis;
  std::optional<scan_request> waiting;
  std::optional<fit_request> pending;

  controls (const panel_context &context, instance_id id)
      : c (context), id (id)
  {
  }

  std::optional<s>
  current () const
  {
    return bound ? c.find<s> (id) : std::nullopt;
  }

  control_projection
  path () const
  {
    return controls_before (*checked (c.editor.with_instance (id)), id,
                            original_frame (*c.original));
  }

  pixel_rect
  bounds () const
  {
    return path ().input.bounds;
  }

  int
  exif () const
  {
    return c.original->facts.exif_orientation;
  }

  void
  notice (const char *text = nullptr)
  {
    gtk_label_set_text (GTK_LABEL (message), text ? text : "");
    gtk_widget_set_visible (message, text != nullptr);
  }

  void
  redraw () const
  {
    if (claim)
      claim->redraw ();
  }

  void
  refresh (const s &p)
  {
    if ((waiting && waiting->edit != c.editor.current ())
        || (detected
            && !std::ranges::equal (
                _geometry_before (**detected, id),
                _geometry_before (*c.editor.current (), id))))
      cancel ();
    for (auto [slider, field] : sliders)
      bauhaus::set_value (slider, p.*field);
    if (crop)
      {
        bauhaus::set_choice (crop, int (p.cropmode));
        bauhaus::set_choice (lens, int (p.mode));
        gtk_widget_set_visible (specific, p.mode == ashift_lens::specific);
        if (!drag && (tool == mode::lines || tool == mode::quad))
          lines = ashift_guides (p, tool == mode::quad, path (), exif ());
        redraw ();
      }
  }

  void
  send (s p, bool recrop = true)
  {
    if (!current ())
      return;
    const auto input = p.axes (bounds (), exif ()).area;
    invalid = !ashift_valid (p, input);
    if (invalid)
      {
        notice (_ ("part of the image would project to infinity, reduce the "
                   "rotation or lens shift"));
        refresh (*current ());
        return;
      }
    notice ();
    if (recrop)
      p = ashift_autocrop (std::move (p), input);
    if (c.actions.send (c.editor.id (), replace_settings{ id, p, active })
        == action_result::rejected)
      {
        invalid = true;
        if (const auto value = current ())
          refresh (*value);
      }
  }

  void
  finish (bool cancel)
  {
    if (auto prior = std::exchange (active, {}))
      c.actions.send (c.editor.id (), end_drag{ *prior, cancel || invalid });
  }

  void
  slide (float s::*field, drag_phase phase, double value)
  {
    auto p = current ();
    if (!p)
      return;
    if (phase == drag_phase::begin)
      active = c.actions.begin (c.editor.id (), id);
    else if (phase == drag_phase::update && active)
      {
        p.value ().*field = float (value);
        send (*p);
      }
    else if (phase == drag_phase::end || phase == drag_phase::cancel)
      finish (phase == drag_phase::cancel);
  }

  void
  slider (GtkWidget *parent, const char *key, float s::*field)
  {
    const auto &spec = slider_spec (s::name, key);
    auto range = field_limits (spec);
    if (field == &s::f_length || field == &s::crop_factor)
      range.reset
          = display_value (spec, module_defaults (c, s::name, id).get (key));
    range.logarithmic = field == &s::f_length || field == &s::aspect;
    auto *w = bauhaus::slider (
        _ (spec.label), range, range.reset,
        [weak = weak_from_this (), field] (drag_phase phase, double v)
          {
            if (auto self = weak.lock ())
              self->slide (field, phase, v);
          });
    gtk::attach<field_address> (w, id, key);
    gtk_widget_set_tooltip_text (w, _ (spec.tooltip));
    gtk_box_append (GTK_BOX (parent), w);
    sliders.emplace_back (w, field);
  }

  GtkWidget *
  chooser (GtkWidget *parent, const char *key, bool cropping)
  {
    const auto &spec = slider_spec (s::name, key);
    std::vector<bauhaus::option> options;
    for (auto name : spec.choices)
      options.push_back ({ int (options.size ()), _ (name) });
    const int reset = cropping && c.preferences
                          ? c.preferences->get (ashift_autocrop_choice)
                          : std::get<std::int32_t> (spec.initial);
    auto *w = bauhaus::chooser (
        _ (spec.label), options, reset,
        [weak = weak_from_this (), cropping] (int choice)
          {
            auto self = weak.lock ();
            if (!self)
              return;
            if (auto p = self->current ())
              {
                if (cropping)
                  {
                    p->cropmode = ashift_crop (choice);
                    if (self->c.preferences)
                      self->c.preferences->set (ashift_autocrop_choice,
                                                choice);
                  }
                else
                  p->mode = ashift_lens (choice);
                self->send (*p);
              }
          },
        reset);
    gtk::attach<field_address> (w, id, key);
    gtk_widget_set_tooltip_text (w, _ (spec.tooltip));
    gtk_box_append (GTK_BOX (parent), w);
    return w;
  }

  void
  cancel ()
  {
    waiting.reset ();
    pending.reset ();
    drag.reset ();
    if (auto stop = std::exchange (analysis, {}))
      stop ();
    if (tool == mode::automatic)
      {
        lines = guides{};
        detected.reset ();
        line_storage.reset ();
        notice ();
      }
  }

  void
  select (mode next)
  {
    cancel ();
    notice ();
    tool = next;
    const auto &stored = tool == mode::automatic ? near_auto : near_draw;
    radius = c.preferences ? c.preferences->get (stored) : stored.initial;
    for (int i = 0; i < 3; ++i)
      gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (toggles[i]),
                                    i + 1 == int (tool));
    for (auto *button : fit_buttons)
      gtk_widget_set_sensitive (button, tool != mode::none);
    lines.clear ();
    if (auto p = current ())
      refresh (*p);
  }

  void
  fit (fit_request request)
  {
    if (auto p = current ())
      {
        if (auto result = ashift_fit (*p, p->axes (bounds (), exif ()), lines,
                                      request.axis, request.control,
                                      request.shift, portrait))
          send (*result, false);
        else
          notice (_ ("automatic correction failed, please correct manually"));
      }
  }

  void
  received (const typed_settings *data)
  {
    analysis = {};
    const auto request = std::exchange (pending, {});
    if (!current () || tool != mode::automatic)
      return;
    if (!data)
      {
        notice (_ ("data pending - please repeat"));
        return;
      }
    const auto &result = data->as<ashift_detection> ();
    drag.reset ();
    detected = c.editor.current ();
    line_storage = result.retained;
    lines = result.lines;
    redraw ();
    if (lines.empty ())
      notice (_ ("not enough structure for automatic correction"));
    else if (request)
      fit (*request);
    else
      notice ();
  }

  void
  analyze (bool edges, bool detail)
  {
    const auto *item = c.find (id);
    if (!item || !c.analyze)
      {
        received (nullptr);
        return;
      }
    notice (_ ("detecting structure"));
    if (!item->enabled)
      {
        if (c.actions.send (c.editor.id (), set_enabled{ id, true })
            == action_result::rejected)
          return received (nullptr);
        if (bound)
          waiting = scan_request{ c.editor.current (), edges, detail };
        return;
      }
    analysis = c.analyze (
        id, measurement_grid::preview,
        [raw = c.original->facts.mosaic (), edges,
         detail] (device_chain &chain, const image_buffer &input,
                  const bound_operation &, const operation_context &context,
                  const memory_budget &budget, std::stop_token stop)
          {
            return typed_settings (
                ashift_structure (chain, input, present (context.frame.native),
                                  raw, edges, detail, budget, stop));
          },
        [weak = weak_from_this ()] (const typed_settings *data)
          {
            if (const auto self = weak.lock (); self && self->bound)
              self->received (data);
          });
  }

  void
  orient (pixel_rect frame)
  {
    if (portrait == (frame.width < frame.height))
      return;
    portrait = frame.width < frame.height;
    for (auto [slider, field] : sliders)
      if (field == &s::lensshift_h || field == &s::lensshift_v)
        bauhaus::set_label (slider, (field == &s::lensshift_h) != portrait
                                        ? _ ("lens shift (horizontal)")
                                        : _ ("lens shift (vertical)"));
  }

  void
  preview (const view_frame *frame)
  {
    if (frame)
      orient (frame->request->options.region);
    else if (analysis)
      cancel ();
    if (waiting && frame && frame->request->closure.root == waiting->edit)
      {
        const auto next = std::exchange (waiting, {});
        analyze (next->edges, next->detail);
      }
  }

  void
  click (int index, GdkModifierType modifiers)
  {
    if (!current ())
      return;
    take ();
    const bool control = modifiers & GDK_CONTROL_MASK,
               shift = modifiers & GDK_SHIFT_MASK;
    if (index < 3)
      {
        const auto m = mode (index + 1);
        const bool repeat = m == mode::automatic && (control || shift);
        select (tool == m && !repeat ? mode::none : m);
        if (tool == mode::automatic)
          analyze (control, shift);
      }
    else
      {
        const fit_request request{ ashift_axis (index - 3), control, shift };
        if (analysis || waiting)
          pending = request;
        else if (lines.empty ())
          {
            select (mode::automatic);
            pending = request;
            analyze (false, false);
          }
        else
          fit (request);
      }
  }

  void
  take ()
  {
    if (!bound || !c.take_canvas || (claim && claim->active ()))
      return;
    auto weak = weak_from_this ();
    const auto move =
        [weak] (drag_phase phase, pointer_sample p, const canvas_frame &frame)
      {
        const auto self = weak.lock ();
        return self && self->move (phase, p, frame);
      };
    claim = c.take_canvas (
        { .drag = move,
          .hover =
              [weak] (std::optional<pointer_sample> at, const canvas_frame &)
            {
              if (const auto self = weak.lock ();
                  self && self->bound && !self->lines.empty ())
                {
                  self->hover
                      = at ? std::optional (pixel_point{ at->x, at->y })
                           : std::nullopt;
                  self->redraw ();
                }
            },
          .scroll =
              [weak] (pointer_sample p, double, double dy,
                      const canvas_frame &f)
            {
              const auto self = weak.lock ();
              if (!self || !self->drag || self->drag->rectangle
                  || self->lines.empty ())
                return false;
              self->radius
                  = std::clamp (self->radius * (dy < 0 ? 1.25 : .8), 4., 100.);
              const auto &stored
                  = self->tool == mode::automatic ? near_auto : near_draw;
              if (self->c.preferences)
                self->c.preferences->set (stored, self->radius);
              if (self->tool == mode::automatic)
                self->move (drag_phase::update, p, f);
              return true;
            },
          .overlay =
              [weak] (GtkSnapshot *snap, const canvas_frame &frame)
            {
              if (auto self = weak.lock (); self && self->current ())
                self->draw (snap, frame);
            },
          .view =
              [weak] (render_options &options)
            {
              if (options.display && options.display->proof)
                return;
              if (auto self = weak.lock (); self && self->bound)
                if (const auto *item = self->c.find (self->id))
                  {
                    const auto image
                        = checked (self->c.editor.with_instance (self->id));
                    unframe (options, *image, self->id);
                    options.unframed.erase (self->id);
                    if (item->enabled)
                      options.uncropped = self->id;
                  }
            },
          .ended =
              [weak]
            {
              if (auto self = weak.lock ())
                self->cancel ();
            },
          .secondary_drag = move });
  }

  void
  draw (GtkSnapshot *snapshot, const canvas_frame &frame)
  {
    const auto project = project_control (frame, c, id);
    if (!project)
      return;
    const auto &shown = frame.image->request;
    const auto &map = frame.map;
    const auto b = map.bounds;
    const auto origin = map.forward ({ b.x - .5, b.y - .5 });
    const double w = b.width * map.scale, h = b.height * map.scale;
    const auto rect = GRAPHENE_RECT_INIT (float (origin.x), float (origin.y),
                                          float (w), float (h));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &rect);
    const auto area = drag && drag->adjusted ? *drag->adjusted
                      : shown->options.uncropped == id
                          ? present (find_instance (*shown->closure.root, id))
                                .params.as<s> ()
                          : s{};
    const auto axes = area.axes (project->bounds, exif ());
    const control_projection display{ tag<space::input> (axes.area), axes };
    const auto a = display.convert ({ area.cl, area.ct }, control_space::input,
                                    control_units::axes);
    const auto z = display.convert ({ area.cr, area.cb }, control_space::input,
                                    control_units::axes);
    const double x = origin.x + w * std::min (a.x, z.x),
                 y = origin.y + h * std::min (a.y, z.y);
    const double width = w * std::abs (z.x - a.x),
                 height = h * std::abs (z.y - a.y);
    if (area.cl || area.ct || area.cr != 1 || area.cb != 1)
      {
        cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_rectangle (cr, origin.x, origin.y, w, h);
        cairo_rectangle (cr, x, y, width, height);
        cairo_set_source_rgba (cr, .2, .2, .2, .8);
        cairo_fill (cr);
        cairo_rectangle (cr, x, y, width, height);
        cairo_set_source_rgba (cr, 1, 1, 1, .9);
        cairo_set_line_width (cr, 1.5);
        cairo_stroke (cr);
      }
    if (gtk_check_button_get_active (GTK_CHECK_BUTTON (show)))
      draw_guides (cr, { grid }, x, y, width, height);
    cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
    for (const auto &guide : lines)
      {
        const auto &l = guide.line;
        const auto a
            = map.forward (project->forward (mask_point{ l.x1, l.y1 }));
        const auto z
            = map.forward (project->forward (mask_point{ l.x2, l.y2 }));
        if (!guide.selected && tool != mode::automatic)
          continue;
        cairo_set_line_width (
            cr, hover && _distance (*hover, a, z) < radius ? 3 : 1.5);
        if (!guide.relevant)
          cairo_set_source_rgba (cr, .3, .3, .3, .8);
        else if (guide.vertical (project->bounds)
                 != (axes.transpose != portrait))
          cairo_set_source_rgba (cr, .8 * !guide.selected, guide.selected, 0,
                                 .8);
        else
          cairo_set_source_rgba (cr, .8 * !guide.selected,
                                 .8 * !guide.selected, guide.selected, .8);
        cairo_move_to (cr, a.x, a.y);
        cairo_line_to (cr, z.x, z.y);
        cairo_stroke (cr);
        if (tool == mode::quad || tool == mode::lines)
          for (auto at : { a, z })
            {
              cairo_arc (cr, at.x, at.y, 5, 0, 2 * G_PI);
              cairo_stroke (cr);
            }
      }
    if (drag && drag->adjusted)
      {
        cairo_save (cr);
        cairo_translate (cr, x + width / 2, y + height / 2);
        cairo_set_source_rgba (cr, 1, 1, 1, .9);
        cairo_set_line_width (cr, 2);
        cairo_arc (cr, 0, 0, width / 30, 0, 2 * G_PI);
        const double arm = width / 5, tip = width / 25;
        for (int i = 0; i < 4; ++i)
          {
            cairo_move_to (cr, 0, 0);
            cairo_line_to (cr, arm, 0);
            cairo_line_to (cr, arm - tip, tip);
            cairo_move_to (cr, arm, 0);
            cairo_line_to (cr, arm - tip, -tip);
            cairo_rotate (cr, G_PI_2);
          }
        cairo_stroke (cr);
        cairo_restore (cr);
      }
    else if (drag && (drag->rectangle || tool == mode::none))
      {
        const auto a = drag->from, z = drag->last;
        cairo_set_source_rgb (cr, 1, 1, 1);
        if (drag->rectangle)
          cairo_rectangle (cr, a.x, a.y, z.x - a.x, z.y - a.y);
        else
          {
            cairo_move_to (cr, a.x, a.y);
            cairo_line_to (cr, z.x, z.y);
          }
        cairo_stroke (cr);
      }
    if (drag && !drag->rectangle && tool == mode::automatic)
      {
        cairo_set_source_rgba (cr, 1, 1, 1, .8);
        cairo_arc (cr, drag->last.x, drag->last.y, radius, 0, 2 * G_PI);
        cairo_stroke (cr);
      }
    cairo_destroy (cr);
  }

  bool
  move (drag_phase phase, pointer_sample pointer, const canvas_frame &frame)
  {
    auto p = current ();
    if (!p)
      return false;
    const auto project = project_control (frame, c, id);
    if (!project)
      return false;
    const auto &map = frame.map;
    const pixel_point at{ pointer.x, pointer.y };
    const auto point = project->normalize (map.reverse (at));
    const bool secondary = pointer.button == GDK_BUTTON_SECONDARY;
    const auto screen
        = [&] (mask_point q) { return map.forward (project->forward (q)); };
    if (phase == drag_phase::begin)
      {
        if (tool == mode::none && !secondary
            && (p->cropmode != ashift_crop::original
                || frame.image->request->options.uncropped != id))
          return false;
        drag = motion{
          at,
          at,
          point,
          lines,
          secondary,
          bool (pointer.modifiers & GDK_SHIFT_MASK) && tool != mode::none
        };
        if (tool == mode::quad
            || (tool == mode::lines && !secondary && !drag->rectangle))
          {
            for (int i = 0; i < int (lines.size ()); ++i)
              {
                const auto &l = lines[i].line;
                const auto a = screen ({ l.x1, l.y1 }),
                           z = screen ({ l.x2, l.y2 });
                if (std::hypot (a.x - at.x, a.y - at.y) < 9)
                  drag->endpoint = 2 * i;
                else if (std::hypot (z.x - at.x, z.y - at.y) < 9)
                  drag->endpoint = 2 * i + 1;
                else if (_distance (at, a, z) < radius)
                  drag->edge = i;
              }
            if (drag->endpoint < 0 && drag->edge < 0)
              {
                if (tool == mode::quad)
                  {
                    drag.reset ();
                    return false;
                  }
                drag->endpoint = 2 * int (lines.size ()) + 1;
                lines.push_back ({ { point.x, point.y, point.x, point.y } });
              }
          }
      }
    if (!drag)
      return false;
    if (phase == drag_phase::cancel)
      {
        lines = std::move (drag->before);
        drag.reset ();
        redraw ();
        return true;
      }
    auto &d = *drag;
    d.last = at;
    if (tool == mode::none && !d.secondary)
      {
        // ashift.c:4576-4591 applies the inverse warp to normalized
        // pointer positions. undo the preview scale separately
        const grid_map sampling (map.bounds, 1, map.grid);
        const auto axes = p->axes (project->bounds, exif ());
        const auto input = [&] (pixel_point q)
          {
            const auto sample = sampling.forward (
                { (q.x - map.origin.x) / (map.bounds.width * map.scale),
                  (q.y - map.origin.y) / (map.bounds.height * map.scale) });
            return axes.reverse (
                project->reverse (tag<space::shown> (sample)));
          };
        const auto a = input (d.from), z = input (at);
        const pixel_point center{ (p->cl + p->cr) * .5 + z.x - a.x,
                                  (p->ct + p->cb) * .5 + z.y - a.y };
        d.adjusted = ashift_autocrop (d.adjusted ? *d.adjusted : *p, axes.area,
                                      center);
      }
    else if (d.endpoint >= 0 || d.edge >= 0)
      {
        const float dx = point.x - d.start.x, dy = point.y - d.start.y;
        const int index = d.endpoint >= 0 ? d.endpoint / 2 : d.edge;
        if (index == int (d.before.size ()))
          {
            lines.back ().line.x2 = point.x;
            lines.back ().line.y2 = point.y;
          }
        else
          {
            const auto &base = d.before[index].line;
            for (int i = 0; i < int (lines.size ()); ++i)
              {
                auto &l = lines[i].line;
                const auto &orig = d.before[i].line;
                const auto adjust
                    = [&] (float x, float y, float &u, float &v, int side)
                  {
                    const bool linked
                        = tool == mode::quad
                          && (((d.endpoint < 0 || d.endpoint % 2 == 0)
                               && x == base.x1 && y == base.y1)
                              || ((d.endpoint < 0 || d.endpoint % 2 == 1)
                                  && x == base.x2 && y == base.y2));
                    if (linked
                        || (i == index
                            && (d.endpoint < 0 || d.endpoint % 2 == side)))
                      {
                        u = x + dx;
                        v = y + dy;
                      }
                  };
                adjust (orig.x1, orig.y1, l.x1, l.y1, 0);
                adjust (orig.x2, orig.y2, l.x2, l.y2, 1);
              }
          }
      }
    else if (tool != mode::none
             && (!d.rectangle
                 || (phase == drag_phase::end
                     && (pointer.modifiers & GDK_SHIFT_MASK))))
      {
        const auto inside = [&] (pixel_point q)
          {
            return (q.x - at.x) * (q.x - d.from.x) <= 0
                   && (q.y - at.y) * (q.y - d.from.y) <= 0;
          };
        for (auto &g : lines)
          {
            if (!g.relevant)
              continue;
            const auto &l = g.line;
            const auto a = screen ({ l.x1, l.y1 }),
                       z = screen ({ l.x2, l.y2 });
            if (d.rectangle ? (inside (a) && inside (z))
                            : _distance (at, a, z) < radius)
              g.selected = !d.secondary;
          }
      }
    if (phase == drag_phase::end)
      {
        const auto from = d.from;
        const auto adjusted = std::move (d.adjusted);
        drag.reset ();
        if (adjusted)
          send (*adjusted, false);
        else if (tool == mode::none)
          {
            const auto axes = p->axes (project->bounds, exif ());
            const auto delta
                = ashift_straighten (axes.reverse (from), axes.reverse (at));
            if (delta != 0)
              {
                p->rotation = std::clamp (p->rotation + delta, -180.f, 180.f);
                send (*p);
              }
          }
        else if (tool == mode::quad)
          {
            const auto before = path ();
            p->quad = { lines[0].line.in (control_space::original, before),
                        lines[1].line.in (control_space::original, before) };
            send (*p, false);
          }
        else if (tool == mode::lines)
          {
            const bool excess = lines.size () > 50;
            const auto before = path ();
            p->lines.clear ();
            for (const auto &g : lines)
              if (g.selected && p->lines.size () < 50)
                p->lines.push_back (
                    g.line.in (control_space::original, before));
            send (*p, false);
            if (excess)
              notice (_ ("only 50 lines can be saved in parameters"));
          }
      }
    redraw ();
    return true;
  }
  void
  button (GtkGrid *panel, int index, const char *label, const char *tooltip)
  {
    auto *button = index < 3 ? gtk_toggle_button_new () : gtk_button_new ();
    if (index < 3)
      toggles[index] = button;
    else
      {
        fit_buttons[index - 3] = button;
        gtk_widget_set_sensitive (button, false);
      }
    gtk_widget_set_hexpand (button, true);
    gtk_widget_add_css_class (button, "flat");
    gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    gtk_widget_set_tooltip_text (button, tooltip);
    gtk_grid_attach (panel, button, index % 3 + 1, index / 3, 1, 1);
    auto *icon = gtk_drawing_area_new ();
    gtk_widget_set_size_request (icon, 18, 18);
    gtk_button_set_child (GTK_BUTTON (button), icon);
    gtk::draw (GTK_DRAWING_AREA (icon),
               [index] (GtkDrawingArea *area, cairo_t *cr, int w, int h)
                 {
                   GdkRGBA color;
                   gtk_widget_get_color (GTK_WIDGET (area), &color);
                   gdk_cairo_set_source_rgba (cr, &color);
                   cairo_translate (cr, w * .5, h * .5);
                   cairo_set_line_width (cr, 1.2);
                   const auto line
                       = [&] (double x, double y, double u, double v)
                     {
                       cairo_move_to (cr, x, y);
                       cairo_line_to (cr, u, v);
                     };
                   switch (index)
                     {
                     case 0:
                       line (-8, -6, -6, -8);
                       cairo_line_to (cr, 5, 3);
                       cairo_line_to (cr, 8, 8);
                       cairo_line_to (cr, 3, 5);
                       cairo_close_path (cr);
                       break;
                     case 1:
                       cairo_rectangle (cr, -7, -7, 14, 14);
                       for (int x : { -7, 7 })
                         for (int y : { -7, 7 })
                           cairo_rectangle (cr, x - 1.5, y - 1.5, 3, 3);
                       break;
                     case 2:
                       for (int x : { -6, -2, 2, 6 })
                         line (x, -7, x * 1.3, 7);
                       break;
                     case 3:
                     case 4:
                     case 5:
                       if (index == 4)
                         cairo_rotate (cr, G_PI_2);
                       cairo_move_to (cr, -7, 7);
                       cairo_line_to (cr, -4, -7);
                       cairo_line_to (cr, 4, index == 5 ? -4 : -7);
                       cairo_line_to (cr, 7, index == 5 ? 4 : 7);
                       cairo_close_path (cr);
                       break;
                     }
                   cairo_stroke (cr);
                 });
    auto mods = std::make_shared<GdkModifierType> ();
    bind_input (button, { .capture = true,
                          .press = [mods] (pointer_sample p)
                            {
                              *mods = p.modifiers;
                              return false;
                            } });
    links.push_back (
        gtk::connect (button, "clicked", [this, mods, index]
                        { click (index, std::exchange (*mods, {})); }));
  }

  void
  build (bool quick)
  {
    slider (box, "rotation", &s::rotation);
    bind_input (box, { .key =
                           [this] (guint key, GdkModifierType mods)
                         {
                           if (mods != GDK_ALT_MASK || !current ())
                             return false;
                           if (key == GDK_KEY_r)
                             {
                               bauhaus::open_editor (sliders.front ().first);
                               return true;
                             }
                           if (key != GDK_KEY_bracketleft
                               && key != GDK_KEY_bracketright)
                             return false;
                           auto p = *current ();
                           const auto range = field_limits (
                               slider_spec (s::name, "rotation"));
                           p.rotation = float (range.stepped (
                               p.rotation, key == GDK_KEY_bracketleft ? 1 : -1,
                               range.soft_min, range.soft_max));
                           send (p);
                           return true;
                         },
                       .capture = true });
    if (!quick)
      {
        crop = chooser (box, "cropmode", true);
        gtk_box_append (GTK_BOX (box), gtk_label_new (_ ("perspective")));
        auto *panel = GTK_GRID (gtk_grid_new ());
        gtk_grid_set_column_spacing (panel, 8);
        gtk_grid_attach (panel, gtk_label_new (_ ("structure")), 0, 0, 1, 1);
        gtk_grid_attach (panel, gtk_label_new (_ ("fit")), 0, 1, 1, 1);
        button (panel, 0, _ ("lines"), _ ("manually draw structure lines"));
        button (panel, 1, _ ("rectangle"),
                _ ("manually define perspective rectangle"));
        button (panel, 2, _ ("auto"),
                _ ("automatically analyze line structure in image\nctrl+click "
                   "for edge enhancement\nshift+click for detail "
                   "enhancement\nctrl+shift+click for both"));
        button (panel, 3, _ ("vertical"),
                _ ("automatically correct for vertical perspective "
                   "distortion\nctrl+click to only fit rotation\nshift+click "
                   "to only fit lens shift"));
        button (panel, 4, _ ("horizontal"),
                _ ("automatically correct for horizontal perspective "
                   "distortion\nctrl+click to only fit rotation\nshift+click "
                   "to only fit lens shift"));
        button (
            panel, 5, _ ("both"),
            _ ("fit both directions and shear\nctrl+click to only fit "
               "rotation\nshift+click to only fit lens "
               "shift\nctrl+shift+click to only fit rotation and lens shift"));
        gtk_box_append (GTK_BOX (box), GTK_WIDGET (panel));
        auto *manual = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
        auto *section
            = GTK_EXPANDER (gtk_expander_new (_ ("manual perspective")));
        gtk_expander_set_child (section, manual);
        gtk_box_append (GTK_BOX (box), GTK_WIDGET (section));
        if (c.preferences)
          {
            gtk_expander_set_expanded (section, c.preferences->get (expanded));
            links.push_back (gtk::connect (
                section, "notify::expanded",
                [this, section]
                  {
                    c.preferences->set (
                        expanded, bool (gtk_expander_get_expanded (section)));
                  }));
          }
        slider (manual, "lensshift_v", &s::lensshift_v);
        slider (manual, "lensshift_h", &s::lensshift_h);
        orient (bounds ());
        slider (manual, "shear", &s::shear);
        lens = chooser (manual, "mode", false);
        specific = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
        gtk_box_append (GTK_BOX (manual), specific);
        slider (specific, "f_length", &s::f_length);
        slider (specific, "crop_factor", &s::crop_factor);
        slider (specific, "aspect", &s::aspect);
        auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
        show = gtk_check_button_new_with_label (_ ("show guides"));
        links.push_back (gtk::connect (show, "toggled",
                                       [this]
                                         {
                                           take ();
                                           redraw ();
                                         }));
        gtk_box_append (GTK_BOX (row), show);
        std::vector<bauhaus::option> names;
        for (auto name : guide_names ())
          names.push_back ({ int (names.size ()), _ (name) });
        auto *chooser = bauhaus::chooser (
            "", names, int (grid),
            [weak = weak_from_this ()] (int pick)
              {
                if (auto self = weak.lock (); self && self->bound)
                  {
                    self->grid = guide_kind (pick);
                    self->redraw ();
                  }
              });
        gtk_box_append (GTK_BOX (row), chooser);
        gtk_box_append (GTK_BOX (box), row);
      }
    gtk_label_set_wrap (GTK_LABEL (message), true);
    gtk_box_append (GTK_BOX (box), message);
    notice ();
    refresh (*current ());
  }

  void
  unbind ()
  {
    bound = false;
    links.clear ();
    claim.reset ();
    cancel ();
    unbind_input (box);
    for (auto &[slider, field] : sliders)
      bauhaus::set_change (slider, {});
    finish (true);
  }
};

panel_content
_panel (const panel_context &context, instance_id id, bool quick)
{
  if (!context.original)
    return field_panel (context, id, quick);
  auto state = std::make_shared<controls> (context, id);
  state->build (quick);
  panel_content panel{ state->box, [state] { state->unbind (); },
                       [state] (const instance &item)
                         {
                           if (state->bound)
                             state->refresh (item.params.as<s> ());
                         },
                       state->sliders.front ().first,
                       [state, quick]
                         {
                           if (!quick)
                             state->select (mode::none);
                         } };
  if (!quick)
    {
      panel.preview = [state] (const view_frame *frame)
        {
          if (state->bound)
            state->preview (frame);
        };
      panel.focus = [state] (bool on)
        {
          if (on)
            state->take ();
          else
            {
              state->claim.reset ();
              state->cancel ();
            }
        };
    }
  return panel;
}
}

panel_content
ashift_panel (const panel_context &context, instance_id id)
{
  return _panel (context, id, false);
}
panel_content
ashift_quick (const panel_context &context, instance_id id)
{
  return _panel (context, id, true);
}
}
