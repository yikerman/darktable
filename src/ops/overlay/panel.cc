/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/overlay/settings.h"
#include "session/thumbnail.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
struct controls
{
  panel_context context;
  instance_id id;
  GtkWidget *target = gtk_overlay_new ();
  GtkWidget *hint = gtk_label_new (_ ("drop\nimage\nfrom filmstrip\nhere"));
  GtkWidget *picture = gtk_picture_new ();
  GtkWidget *label = gtk_label_new (_ ("alignment"));
  std::array<GtkToggleButton *, 9> buttons{};
  gtk::connections links{};
  std::optional<job<document_data>> incoming{};
  std::optional<job<thumbnail_result>> preview{};
  std::optional<valid_edit> before{};
  std::optional<layer_source> shown{};
  std::optional<gtk::wakeup> loaded{}, rendered{};
  session_id generation{};

  controls (const panel_context &context, instance_id id)
      : context (context), id (id)
  {
  }

  void
  cancel ()
  {
    cancel_transfer (target);
    if (auto old = std::exchange (incoming, {}))
      old->cancel ();
    before.reset ();
  }

  void
  unbind ()
  {
    cancel ();
    if (preview)
      preview->cancel ();
    loaded.reset ();
    rendered.reset ();
    unbind_transfer (target);
    unbind_input (label);
    links.clear ();
  }

  void
  align (int anchor)
  {
    if (auto now = context.find<overlay_settings> (id))
      {
        gtk_toggle_button_set_active (buttons[anchor], true);
        now->alignment = anchor;
        context.actions.send (context.editor.id (),
                              replace_settings{ id, *now });
      }
  }

  GtkWidget *
  alignment ()
  {
    auto *grid = GTK_GRID (gtk_grid_new ());
    gtk_grid_set_row_spacing (grid, 3);
    gtk_grid_set_column_spacing (grid, 3);
    gtk_widget_set_hexpand (label, true);
    gtk_label_set_xalign (GTK_LABEL (label), 0);
    gtk_grid_attach (grid, label, 0, 0, 1, 3);
    bind_input (label,
                { .double_click = [this] (pointer_sample) { align (4); } });
    constexpr std::array names{ N_ ("top left"),    N_ ("top center"),
                                N_ ("top right"),   N_ ("middle left"),
                                N_ ("center"),      N_ ("middle right"),
                                N_ ("bottom left"), N_ ("bottom center"),
                                N_ ("bottom right") };
    for (int i = 0; i < 9; ++i)
      {
        auto *button = gtk_toggle_button_new ();
        buttons[i] = GTK_TOGGLE_BUTTON (button);
        if (i)
          gtk_toggle_button_set_group (buttons[i], buttons[0]);
        gtk_widget_add_css_class (button, "flat");
        gtk_widget_add_css_class (button, "image-button");
        gtk_widget_set_tooltip_text (button, _ (names[i]));
        gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                        GTK_ACCESSIBLE_PROPERTY_LABEL,
                                        _ (names[i]), -1);
        auto *icon = gtk_drawing_area_new ();
        gtk_widget_set_size_request (icon, 15, 15);
        gtk::draw (GTK_DRAWING_AREA (icon),
                   [i] (GtkDrawingArea *self, cairo_t *cr, int w, int h)
                     {
                       GdkRGBA color;
                       gtk_widget_get_color (GTK_WIDGET (self), &color);
                       gdk_cairo_set_source_rgba (cr, &color);
                       cairo_set_line_width (cr, 1);
                       const double x = .5 + (i % 3) * (w - 1) / 2;
                       const double y = .5 + (i / 3) * (h - 1) / 2;
                       if (i % 3 != 1 || i == 4)
                         {
                           cairo_move_to (cr, x, 0);
                           cairo_line_to (cr, x, h);
                         }
                       if (i / 3 != 1 || i == 4)
                         {
                           cairo_move_to (cr, 0, y);
                           cairo_line_to (cr, w, y);
                         }
                       cairo_stroke (cr);
                     });
        gtk_button_set_child (GTK_BUTTON (button), icon);
        gtk_grid_attach (grid, button, i % 3 + 1, i / 3, 1, 1);
        links.push_back (
            gtk::connect (button, "clicked", [this, i] { align (i); }));
      }
    return GTK_WIDGET (grid);
  }

  void
  install (std::optional<document_data> layer)
  {
    auto now = context.find<overlay_settings> (id);
    if (!now)
      return;
    revision_resources resources;
    if (layer)
      {
        const auto &destination = context.layers.document->version ();
        if (!layer->version.head
            || !context.layers.current (generation, layer->version.id))
          return;
        if (destination.head
            && layer->resources.revisions.contains (*destination.head))
          throw std::invalid_argument (_ ("cannot use an image that uses the "
                                          "current image as an overlay"));
        resources = std::move (layer->resources);
        resources.revisions.emplace (*layer->version.head, layer->root);
        now->layer = { layer->version.head };
        now->source = overlay_source::image;
      }
    else
      {
        now->layer = {};
        now->source = overlay_source::current;
      }
    const auto next = checked (apply_preset (*context.editor.current (), id,
                                             { *now, { "layer", "source" } }));
    context.layers.install (next, std::move (resources));
  }

  bool
  drop (const transfer_payload &value)
  {
    const auto *photos = std::get_if<version_transfer> (&value);
    const auto &host = context.layers;
    if (!photos || !context.find (id) || !context.workers || !host.current)
      return false;
    const auto photo = photos->versions.front ();
    if (!host.current (photos->session, photo))
      return false;
    cancel ();
    if (photo == host.document->version ().id)
      {
        install ({});
        return true;
      }
    generation = photos->session;
    before = context.editor.current ();
    incoming = context.workers->submit (
        [load = host.load, photo] (std::stop_token stop)
          {
            check_canceled (stop);
            auto data = load (photo);
            if (!data.resources.originals.at (data.version.source))
              throw unavailable_original ();
            return data;
          },
        loaded->remote ());
    return incoming.has_value ();
  }

  void
  build (std::weak_ptr<controls> weak)
  {
    loaded.emplace (
        [weak]
          {
            if (auto s = weak.lock ())
              if (auto next = take_finished (s->incoming);
                  next && s->before == s->context.editor.current ())
                s->install (next->get ());
          });
    rendered.emplace (
        [weak]
          {
            if (auto s = weak.lock ())
              if (auto reply = take_finished (s->preview);
                  reply && s->context.find (s->id))
                {
                  g_autoptr (GdkTexture) texture
                      = frame_texture (reply->get ().frame);
                  gtk_picture_set_paintable (GTK_PICTURE (s->picture),
                                             GDK_PAINTABLE (texture));
                }
          });
    auto *cross = gtk_drawing_area_new ();
    gtk_widget_set_size_request (target, 150, 150);
    gtk_widget_set_halign (target, GTK_ALIGN_START);
    gtk_overlay_set_child (GTK_OVERLAY (target), cross);
    gtk_overlay_add_overlay (GTK_OVERLAY (target), hint);
    gtk_overlay_add_overlay (GTK_OVERLAY (target), picture);
    g_autoptr (PangoAttrList) font = pango_attr_list_new ();
    pango_attr_list_insert (font, pango_attr_weight_new (PANGO_WEIGHT_BOLD));
    pango_attr_list_insert (font,
                            pango_attr_size_new_absolute (12 * PANGO_SCALE));
    gtk_label_set_attributes (GTK_LABEL (hint), font);
    gtk_accessible_update_property (GTK_ACCESSIBLE (target),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    gtk_label_get_text (GTK_LABEL (hint)), -1);
    gtk::draw (GTK_DRAWING_AREA (cross),
               [] (GtkDrawingArea *self, cairo_t *cr, int w, int h)
                 {
                   cairo_set_line_width (cr, 3);
                   cairo_set_source_rgb (cr, .15, .15, .15);
                   cairo_rectangle (cr, 0, 0, w, h);
                   if (gtk_widget_get_state_flags (
                           gtk_widget_get_parent (GTK_WIDGET (self)))
                       & GTK_STATE_FLAG_DROP_ACTIVE)
                     cairo_fill (cr);
                   cairo_move_to (cr, 0, 0);
                   cairo_line_to (cr, w, h);
                   cairo_move_to (cr, 0, h);
                   cairo_line_to (cr, w, 0);
                   cairo_stroke (cr);
                 });
    links.push_back (gtk::connect (target, "state-flags-changed", [cross]
                                     { gtk_widget_queue_draw (cross); }));
    bind_transfer (target,
                   [weak] (transfer_payload value, std::optional<drop_point>)
                     {
                       const auto s = weak.lock ();
                       return s && s->drop (value);
                     });
  }

  void
  refresh (const overlay_settings &p)
  {
    if (before && before != context.editor.current ())
      cancel ();
    gtk_toggle_button_set_active (buttons[p.alignment], true);
    const bool empty
        = p.source == overlay_source::image && p.layer == layer_source{};
    gtk_widget_set_visible (hint, empty);
    gtk_widget_set_visible (gtk_overlay_get_child (GTK_OVERLAY (target)),
                            empty);
    gtk_widget_set_visible (picture, !empty);
    const auto key = empty ? std::nullopt : std::optional (p.layer);
    if (shown == key)
      return;
    shown = key;
    gtk_widget_set_tooltip_text (target, nullptr);
    gtk_picture_set_paintable (GTK_PICTURE (picture), nullptr);
    if (auto old = std::exchange (preview, {}))
      old->cancel ();
    const auto &host = context.layers;
    if (!shown || !host.monitor || !context.workers)
      return;
    const auto &owned = host.document->resources;
    const auto root = shown->revision ? owned.revisions.at (*shown->revision)
                                      : context.editor.current ();
    if (!owned.originals.at (root->source))
      {
        gtk_widget_set_tooltip_text (target, _ ("overlay image is offline"));
        return;
      }
    auto ticket = std::make_shared<const thumbnail_request> (
        thumbnail_request{ {},
                           { {}, root->source, shown->revision },
                           thumbnail_kind::edited,
                           150 * gtk_widget_get_scale_factor (target),
                           host.monitor (),
                           root,
                           owned });
    preview = context.workers->submit (
        [ticket] (std::stop_token stop)
          { return render_thumbnail (ticket, stop); }, rendered->remote ());
  }
};
}

panel_content
overlay_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  const auto state = std::make_shared<controls> (context, id);
  state->build (state);
  auto *box = GTK_BOX (panel.widget);
  gtk_box_prepend (box, state->target);
  auto *placement = gtk_label_new (_ ("placement"));
  gtk_box_insert_child_after (box, placement,
                              field_control (panel, "opacity"));
  const auto image = field_control (panel, "scale_img");
  const auto marker = field_control (panel, "scale_svg");
  gtk_box_insert_child_after (box, state->alignment (), marker);
  panel.refresh
      = [state, image, marker, refresh = panel.refresh] (const instance &item)
    {
      refresh (item);
      const auto p = item.params.as<overlay_settings> ();
      const bool advanced = p.scale_base == overlay_scale::advanced;
      gtk_widget_set_visible (image, advanced);
      gtk_widget_set_visible (marker, advanced);
      state->refresh (p);
    };
  panel.refresh (present (context.find (id)));
  panel.unbind = [state, unbind = panel.unbind]
    {
      state->unbind ();
      unbind ();
    };
  panel.reset = [state] { state->cancel (); };
  return panel;
}
}
