/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/icc.h"
#include "ops/colorcorrection/settings.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
namespace
{
using settings = colorcorrection_settings;
constexpr double inset = 5;
constexpr double limit = settings::chroma_limit;

struct endpoint
{
  float settings::*a;
  float settings::*b;

  pixel_point
  at (const settings &p) const
  {
    return { p.*a, p.*b };
  }

  void
  move (settings &p, pixel_point point) const
  {
    p.*a = float (std::clamp (point.x, -limit, limit));
    p.*b = float (std::clamp (point.y, -limit, limit));
  }
};

constexpr endpoint shadows{ &settings::loa, &settings::lob };
constexpr endpoint highlights{ &settings::hia, &settings::hib };

struct grid
{
  double width, height;

  pixel_point
  place (pixel_point chroma) const
  {
    return { width * (.5 + chroma.x / (2 * limit)),
             height * (.5 + chroma.y / (2 * limit)) };
  }

  pixel_point
  chroma (pointer_sample pointer) const
  {
    const auto x = std::clamp (pointer.x - inset, 0., width);
    const auto y = std::clamp (height - 1 - pointer.y + inset, 0., height);
    return { limit * (2 * x / width - 1), limit * (2 * y / height - 1) };
  }
};

grid
_grid (int width, int height)
{
  return { std::max (1., width - 2 * inset),
           std::max (1., height - 2 * inset) };
}

auto
_swatch_transform ()
{
  const icc::profile_handle lab (cmsCreateLab4Profile (nullptr),
                                 cmsCloseProfile);
  const icc::profile_handle rgb (cmsCreate_sRGBProfile (), cmsCloseProfile);
  std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
      lab && rgb ? cmsCreateTransform (lab.get (), TYPE_Lab_DBL, rgb.get (),
                                       TYPE_RGB_DBL, INTENT_PERCEPTUAL, 0)
                 : nullptr,
      cmsDeleteTransform);
  if (!transform)
    throw std::runtime_error (
        "cannot create color correction swatch transform");
  return transform;
}

struct correction_grid
{
  panel_context context;
  instance_id id;
  decltype (_swatch_transform ()) transform = _swatch_transform ();
  GtkWidget *area = nullptr;
  settings value{};
  const endpoint *selected = nullptr;
  std::optional<gesture> active{};

  void
  redraw () const
  {
    gtk_widget_queue_draw (area);
  }

  void
  draw (const paint_context &ctx) const
  {
    constexpr int cells = 8;
    constexpr double lightness = 53.390011;
    const double span = value.saturation * lightness * .05 * limit;
    std::array<cmsCIELab, cells * cells> lab{};
    for (int j = 0; j < cells; ++j)
      for (int i = 0; i < cells; ++i)
        lab[j * cells + i] = { lightness, span * (i / (cells - 1.) - .5),
                               span * (j / (cells - 1.) - .5) };
    std::array<std::array<double, 3>, cells * cells> colors{};
    cmsDoTransform (transform.get (), lab.data (), colors.data (),
                    lab.size ());

    const auto g = _grid (ctx.width, ctx.height);
    auto *cr = ctx.cr;
    cairo_set_source_rgb (cr, .2, .2, .2);
    cairo_paint (cr);
    cairo_translate (cr, inset, inset + g.height);
    cairo_scale (cr, 1, -1);
    cairo_set_antialias (cr, CAIRO_ANTIALIAS_NONE);
    for (int j = 0; j < cells; ++j)
      for (int i = 0; i < cells; ++i)
        {
          const auto [r, g_, b] = colors[j * cells + i];
          cairo_set_source_rgb (cr, r, g_, b);
          cairo_rectangle (cr, i * g.width / cells, j * g.height / cells,
                           g.width / cells - 1, g.height / cells - 1);
          cairo_fill (cr);
        }

    const auto lo = g.place (shadows.at (value));
    const auto hi = g.place (highlights.at (value));
    cairo_set_antialias (cr, CAIRO_ANTIALIAS_DEFAULT);
    cairo_set_line_width (cr, 2);
    cairo_set_source_rgb (cr, .6, .6, .6);
    cairo_move_to (cr, lo.x, lo.y);
    cairo_line_to (cr, hi.x, hi.y);
    cairo_stroke (cr);
    const auto handle
        = [cr, this] (const endpoint &tip, pixel_point point, double gray)
      {
        cairo_set_source_rgb (cr, gray, gray, gray);
        cairo_arc (cr, point.x, point.y, selected == &tip ? 5 : 3, 0,
                   2 * std::numbers::pi);
        cairo_fill (cr);
      };
    handle (shadows, lo, .1);
    handle (highlights, hi, .9);
  }

  pixel_point
  chroma (pointer_sample pointer) const
  {
    return _grid (gtk_widget_get_width (area), gtk_widget_get_height (area))
        .chroma (pointer);
  }

  void
  select (pointer_sample pointer, const settings &p)
  {
    const auto point = chroma (pointer);
    const auto distance
        = [point] (const endpoint &tip, const settings &current)
      {
        const auto tip_at = tip.at (current);
        return std::hypot (point.x - tip_at.x, point.y - tip_at.y);
      };
    const auto lo = distance (shadows, p);
    const auto hi = distance (highlights, p);
    selected = std::min (lo, hi) >= 5 ? nullptr
               : lo < hi              ? &shadows
                                      : &highlights;
    if (selected)
      gtk_widget_grab_focus (area);
    redraw ();
  }

  void
  send (const settings &p) const
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ id, p, active });
  }

  void
  finish (bool cancel)
  {
    if (const auto token = std::exchange (active, {}))
      context.actions.send (token->session, end_drag{ *token, cancel });
  }

  void
  drag (drag_phase phase, pointer_sample pointer)
  {
    if (phase == drag_phase::end || phase == drag_phase::cancel)
      {
        finish (phase == drag_phase::cancel);
        return;
      }
    auto p = context.find<settings> (id);
    if (!p)
      return;
    if (phase == drag_phase::begin)
      {
        select (pointer, *p);
        if (selected)
          active = context.actions.begin (context.editor.id (), id);
      }
    else if (active)
      {
        selected->move (*p, chroma (pointer));
        send (*p);
      }
  }

  void
  reset (pointer_sample pointer)
  {
    if (auto p = context.find<settings> (id))
      {
        select (pointer, *p);
        if (selected)
          selected->move (*p, { 0, 0 });
        else
          *p = {};
        send (*p);
      }
  }

  bool
  scroll (double dy)
  {
    if (auto p = context.find<settings> (id); dy && p)
      {
        p->saturation = float (std::clamp (p->saturation - .1 * dy, -3., 3.));
        send (*p);
        return true;
      }
    return false;
  }

  bool
  key (guint key, GdkModifierType modifiers)
  {
    auto p = context.find<settings> (id);
    if (!p || !selected)
      return false;
    auto point = selected->at (*p);
    const double step = .5
                        * (modifiers & GDK_SHIFT_MASK     ? 10
                           : modifiers & GDK_CONTROL_MASK ? .1
                                                          : 1);
    switch (key)
      {
      case GDK_KEY_Up:
      case GDK_KEY_KP_Up:
        point.y += step;
        break;
      case GDK_KEY_Down:
      case GDK_KEY_KP_Down:
        point.y -= step;
        break;
      case GDK_KEY_Left:
      case GDK_KEY_KP_Left:
        point.x -= step;
        break;
      case GDK_KEY_Right:
      case GDK_KEY_KP_Right:
        point.x += step;
        break;
      default:
        return false;
      }
    selected->move (*p, point);
    send (*p);
    return true;
  }
};
}

panel_content
colorcorrection_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto state = std::make_shared<correction_grid> (context, id);
  state->value = present (context.find<settings> (id));
  auto *area
      = drawing_area (_ ("grid"), 140, 140, [state] (const paint_context &ctx)
                        { state->draw (ctx); });
  state->area = area;
  panel.primary = area;
  gtk_widget_set_focusable (area, true);
  gtk_widget_set_tooltip_text (area,
                               _ ("drag the line for split-toning. bright "
                                  "means highlights, dark means shadows. "
                                  "use mouse wheel to change saturation."));
  auto *frame = gtk_aspect_frame_new (.5, .5, 1, false);
  gtk_aspect_frame_set_child (GTK_ASPECT_FRAME (frame), area);
  gtk_box_prepend (GTK_BOX (panel.widget), frame);
  bind_input (
      area,
      { .drag = [state] (drag_phase phase, pointer_sample p)
          { state->drag (phase, p); },
        .motion =
            [state] (pointer_sample p)
          {
            if (const auto current = state->context.find<settings> (state->id))
              state->select (p, *current);
          },
        .scroll = [state] (pointer_sample, double, double dy)
          { return state->scroll (dy); },
        .key = [state] (guint key, GdkModifierType modifiers)
          { return state->key (key, modifiers); },
        .double_click = [state] (pointer_sample p) { state->reset (p); },
        .discrete = true });

  panel.refresh
      = [refresh = std::move (panel.refresh), state] (const instance &item)
    {
      refresh (item);
      state->value = item.params.as<settings> ();
      state->redraw ();
    };
  panel.unbind = [unbind = std::move (panel.unbind), area]
    {
      unbind_input (area);
      unbind ();
    };
  return panel;
}
}
