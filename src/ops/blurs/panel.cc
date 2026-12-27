/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/typed_panel.hpp"

#include <array>
#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
struct preview
{
  blurs_settings params;
  gtk::source resize{};
  int size = 0;
  std::vector<unsigned char> mask{};

  void
  paint (cairo_t *cr, int width)
  {
    if (width < 4)
      return;
    const int stride = cairo_format_stride_for_width (CAIRO_FORMAT_A8, width);
    if (size != width)
      {
        const auto weights = blur_shape (params, width, true);
        mask.resize (width * stride);
        for (int y = 0; y < width; ++y)
          for (int x = 0; x < width; ++x)
            mask[y * stride + x] = std::lround (255 * weights[y * width + x]);
        size = width;
      }
    auto *surface = cairo_image_surface_create_for_data (
        mask.data (), CAIRO_FORMAT_A8, width, width, stride);
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_mask_surface (cr, surface, 0, 0);
    cairo_surface_destroy (surface);
  }
};

panel_content
_build (const panel_context &context, instance_id id, bool quick)
{
  auto panel = field_panel (context, id, quick);
  const auto initial = present (context.find<blurs_settings> (id));
  typed_panel<blurs_settings> old (context, id);
  auto *radius = old.slider ("radius", &blurs_settings::legacy_radius, 1);
  auto legacy = old.content ();
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append (GTK_BOX (box), legacy.widget);
  gtk_box_append (GTK_BOX (box), panel.widget);
  std::function<void (const blurs_settings &)> show;
  if (!quick)
    {
      auto view = std::make_shared<preview> ();
      auto *area = drawing_area (_ ("blur shape"), 1, 1,
                                 [view] (const paint_context &ctx)
                                   { view->paint (ctx.cr, ctx.width); });
      gtk_box_prepend (GTK_BOX (panel.widget), area);
      // the scrolled sidebar must finish allocation before requesting a square
      gtk::on (area, "resize",
               [view] (GtkDrawingArea *self, int width, int height)
                 {
                   if (width != height)
                     view->resize = gtk::idle (
                         [area = gtk::weak (self), width]
                           {
                             if (area)
                               gtk_drawing_area_set_content_height (
                                   area.get (), width);
                           });
                 });
      std::array lens{ field_control (panel, "blades"),
                       field_control (panel, "concavity"),
                       field_control (panel, "linearity"),
                       field_control (panel, "rotation") };
      std::array motion{ field_control (panel, "angle"),
                         field_control (panel, "curvature"),
                         field_control (panel, "offset") };
      show = [=] (const blurs_settings &p)
        {
          for (auto *w : lens)
            gtk_widget_set_visible (w, p.type == blur_type::lens);
          for (auto *w : motion)
            gtk_widget_set_visible (w, p.type == blur_type::motion);
          if (view->params != p)
            {
              view->params = p;
              view->size = 0;
              gtk_widget_queue_draw (area);
            }
        };
    }
  const auto update = [current = panel.widget, previous = legacy.widget,
                       show] (const blurs_settings &p)
    {
      gtk_widget_set_visible (previous, p.legacy_radius != 0);
      gtk_widget_set_visible (current, p.legacy_radius == 0);
      if (show)
        show (p);
    };
  update (initial);
  return { box,
           [panel, legacy]
             {
               panel.unbind ();
               legacy.unbind ();
             },
           [panel, legacy, update] (const instance &item)
             {
               panel.refresh (item);
               legacy.refresh (item);
               update (item.params.as<blurs_settings> ());
             },
           initial.legacy_radius ? radius : panel.primary };
}
}

panel_content
blurs_panel (const panel_context &context, instance_id id)
{
  return _build (context, id, false);
}

panel_content
blurs_quick (const panel_context &context, instance_id id)
{
  return _build (context, id, true);
}
}
