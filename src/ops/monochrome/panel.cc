/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_monochrome_swatch_cpu.h"
#include "ops/monochrome/settings.h"
#include "runtime/analysis.h"
#include "runtime/point.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <HalideBuffer.h>
#include <algorithm>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
struct grid
{
  double side, left, top;
  grid (int width, int height)
      : side (std::max (1, std::min (width, height) - 10)),
        left ((width - side) / 2.), top ((height - side) / 2.)
  {
  }
};

struct filter
{
  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr;
  std::optional<gesture> active{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  float a = 0, b = 0, size = 2;
  gtk::connection picking{};

  void
  refresh (const monochrome_settings &p)
  {
    pending.reset ();
    a = p.a;
    b = p.b;
    size = p.size;
    if (area)
      gtk_widget_queue_draw (area);
  }

  void
  draw (const paint_context &ctx) const
  {
    const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).from_xyz;
    auto *surface = cairo_image_surface_create (CAIRO_FORMAT_RGB24, 8, 8);
    Halide::Runtime::Buffer<uint32_t, 2> cells (
        static_cast<uint32_t *> (
            static_cast<void *> (cairo_image_surface_get_data (surface))),
        8, 8);
    const auto status
        = dt_hl_monochrome_swatch_cpu (a, b, size, m[0], m[1], m[2], m[3],
                                       m[4], m[5], m[6], m[7], m[8], cells);
    if (status)
      {
        cairo_surface_destroy (surface);
        return;
      }
    cairo_surface_mark_dirty (surface);
    const grid g (ctx.width, ctx.height);
    auto *cr = ctx.cr;
    cairo_translate (cr, g.left, g.top);
    cairo_rectangle (cr, 0, 0, g.side, g.side);
    cairo_clip (cr);
    cairo_save (cr);
    cairo_scale (cr, g.side / 8, g.side / 8);
    cairo_set_source_surface (cr, surface, 0, 0);
    cairo_pattern_set_filter (cairo_get_source (cr), CAIRO_FILTER_NEAREST);
    cairo_paint (cr);
    cairo_surface_destroy (surface);
    cairo_restore (cr);
    cairo_set_source_rgb (cr, .2, .2, .2);
    cairo_set_line_width (cr, 1);
    for (int i = 1; i < 8; ++i)
      {
        const double x = i * g.side / 8;
        cairo_move_to (cr, x, 0);
        cairo_line_to (cr, x, g.side);
        cairo_move_to (cr, 0, x);
        cairo_line_to (cr, g.side, x);
      }
    cairo_stroke (cr);
    cairo_set_line_width (cr, 2);
    cairo_set_source_rgb (cr, .7, .7, .7);
    cairo_arc (cr, (.5 + a / 256.) * g.side, (.5 - b / 256.) * g.side,
               .22 * size * g.side, 0, 2 * G_PI);
    cairo_stroke (cr);
  }

  void
  change (float x, float y, float width)
  {
    auto next = context.find<monochrome_settings> (id);
    if (!next)
      return;
    next->a = x;
    next->b = y;
    next->size = std::clamp (width, .5f, 3.f);
    context.actions.send (
        context.editor.id (),
        replace_settings{ id, operation_values (*next), active });
  }

  void
  drag (drag_phase phase, pointer_sample sample)
  {
    const auto session = context.editor.id ();
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (area);
        pending.reset ();
        active = context.actions.begin (session, id);
      }
    if (!active)
      return;
    if (phase != drag_phase::cancel)
      {
        const grid g (gtk_widget_get_width (area),
                      gtk_widget_get_height (area));
        change (256 * (std::clamp ((sample.x - g.left) / g.side, 0., 1.) - .5),
                256 * (.5 - std::clamp ((sample.y - g.top) / g.side, 0., 1.)),
                size);
      }
    if (phase == drag_phase::end || phase == drag_phase::cancel)
      if (const auto token = std::exchange (active, {}))
        context.actions.send (session,
                              end_drag{ *token, phase == drag_phase::cancel });
  }

  bool
  key (guint key, GdkModifierType mods)
  {
    const float step = mods & GDK_CONTROL_MASK ? .1f : 1.f;
    switch (key)
      {
      case GDK_KEY_Up:
        change (a, std::min (128.f, b + step), size);
        break;
      case GDK_KEY_Down:
        change (a, std::max (-128.f, b - step), size);
        break;
      case GDK_KEY_Left:
        change (std::max (-128.f, a - step), b, size);
        break;
      case GDK_KEY_Right:
        change (std::min (128.f, a + step), b, size);
        break;
      case GDK_KEY_Page_Up:
        change (a, b, size + .1f);
        break;
      case GDK_KEY_Page_Down:
        change (a, b, size - .1f);
        break;
      case GDK_KEY_Home:
        change (0, 0, 2);
        break;
      default:
        return false;
      }
    return true;
  }

  void
  pick ()
  {
    pending = std::make_shared<const edit_session::snapshot> (
        context.editor.current ());
    context.pick_area (
        id, measurement_space::lab,
        [weak = std::weak_ptr (pending), this] (const picker_values &v)
          {
            const auto request = weak.lock ();
            if (!request)
              return;
            pending.reset ();
            if (*request != context.editor.current ())
              return;
            const float spread = (v.maximum[1] - v.minimum[1])
                                 + (v.maximum[2] - v.minimum[2]);
            change (v.mean[1], v.mean[2], spread / 128.f);
          });
  }
};

void
_add_grid (panel_content &panel, const std::shared_ptr<filter> &state)
{
  auto *area = drawing_area (_ ("virtual color filter"), 140, 180,
                             [state] (const paint_context &ctx)
                               { state->draw (ctx); });
  state->area = area;
  panel.primary = area;
  gtk_widget_set_focusable (area, true);
  gtk_widget_set_vexpand (area, true);
  gtk_widget_set_tooltip_text (area,
                               _ ("drag to choose a color, scroll to change "
                                  "the filter size, double-click to reset"));
  gtk_box_prepend (GTK_BOX (panel.widget), area);
  bind_input (area,
              { .drag = [state] (drag_phase phase, pointer_sample p)
                  { state->drag (phase, p); },
                .scroll =
                    [state] (pointer_sample, double, double dy)
                  {
                    if (!dy)
                      return false;
                    state->change (state->a, state->b, state->size - dy * .1);
                    return true;
                  },
                .key = [state] (guint key, GdkModifierType mods)
                  { return state->key (key, mods); },
                .double_click
                = [state] (pointer_sample) { state->change (0, 0, 2); } });
}

panel_content
_panel (const panel_context &context, instance_id id, bool quick)
{
  auto panel = field_panel (context, id, quick);
  auto state = std::make_shared<filter> (filter{ context, id });
  auto *pick
      = bauhaus::add_picker (panel.primary, _ ("pick filter from image"));
  gtk_widget_set_sensitive (pick, bool (context.pick_area));
  if (context.pick_area)
    state->picking
        = gtk::connect (pick, "clicked", [s = state.get ()] { s->pick (); });
  if (!quick)
    _add_grid (panel, state);
  state->refresh (present (context.find<monochrome_settings> (id)));
  panel.refresh
      = [refresh = std::move (panel.refresh), state] (const instance &item)
    {
      refresh (item);
      state->refresh (item.params.as<monochrome_settings> ());
    };
  panel.unbind = [unbind = std::move (panel.unbind), state]
    {
      state->pending.reset ();
      state->picking = {};
      if (state->area)
        unbind_input (state->area);
      unbind ();
    };
  return panel;
}
}

panel_content
monochrome_panel (const panel_context &context, instance_id id)
{
  return _panel (context, id, false);
}

panel_content
monochrome_quick (const panel_context &context, instance_id id)
{
  return _panel (context, id, true);
}
}
