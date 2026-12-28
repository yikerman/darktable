/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "panel.hpp"
#include "dt_hl_mapping_swatches_cpu.h"
#include "ir/edit_codec.h"
#include "runtime/point.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <HalideBuffer.h>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
using params = colormapping_settings;

settings
colormapping_defaults (const panel_context &context, instance_id)
{
  if (context.preferences)
    {
      const auto text = context.preferences->text (params::name, "source");
      if (!text.empty ())
        try
          {
            gsize size;
            g_autofree auto *data = g_base64_decode (text.c_str (), &size);
            auto saved = decode_settings ({ data, size }).values;
            if (saved.is<params> ())
              {
                auto p = saved.as<params> ();
                return params{ .n = p.n, .source = std::move (p.source) };
              }
          }
        catch (const std::invalid_argument &)
          {
            // discard an unreadable preference without touching saved edits
          }
    }
  return params{};
}

namespace
{
void
_remember (settings_store &store, const params &p)
{
  const auto bytes = encode_settings (
      { params{ .n = p.n, .source = p.source }, { "n", "source" } });
  g_autofree auto *text = g_base64_encode (bytes.data (), bytes.size ());
  store.set_text (params::name, "source", text);
}

void
_draw (const paint_context &ctx, const mapping_palette &palette, int n)
{
  auto *cr = ctx.cr;
  cairo_set_source_rgb (cr, .2, .2, .2);
  cairo_paint (cr);
  cairo_translate (cr, 5, 5);
  const double width = (ctx.width - 10. - 2. * (n - 1)) / n;
  const double height = ctx.height - 10.;
  const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).from_xyz;
  std::array<float, 27> colors;
  Halide::Runtime::Buffer<float, 3> cells (colors.data (), 3, 3, 3);
  for (int i = 0; i < n; ++i)
    {
      const auto c = palette.clusters.empty () ? mapping_cluster{}
                                               : palette.clusters[i];
      if (dt_hl_mapping_swatches_cpu (c.a, c.b, c.sigma_a, c.sigma_b, m[0],
                                      m[1], m[2], m[3], m[4], m[5], m[6], m[7],
                                      m[8], cells))
        return;
      for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
          {
            cairo_set_source_rgb (cr, cells (0, x, y), cells (1, x, y),
                                  cells (2, x, y));
            cairo_rectangle (cr, width * x / 3, height * y / 3, width / 3 - .5,
                             height / 3 - .5);
            cairo_fill (cr);
          }
      cairo_translate (cr, width + 2, 0);
    }
}

using palette_result = std::pair<mapping_palette, memory_budget::claim>;

typed_settings
_palette (device_chain &, const image_buffer &lab, const bound_operation &op,
          const operation_context &, const memory_budget &budget,
          std::stop_token stop)
{
  using palette = mapping_palette;
  const auto count = op.settings.as<params> ().n;
  auto keep = budget.reserve (
      sizeof (palette) + count * sizeof (mapping_cluster), stop);
  // distribution and scan use at most 64 partial histograms
  const auto scratch = budget.reserve (
      sizeof (float) * (66 * palette::bins + 65 * 4 + 10 * palette::limit),
      stop);
  return typed_settings (
      palette_result{ acquire_palette (lab, count, stop), std::move (keep) });
}

struct controls
{
  panel_context context;
  instance_id id;
  palette_request request;
  params value;
  std::optional<gesture> drag{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  gtk::connections links{};
  gtk::source resize{};
  std::array<GtkWidget *, 2> grids{};
  std::function<void ()> cancel{};

  void
  finish (bool cancel)
  {
    if (const auto token = std::exchange (drag, {}))
      context.actions.send (token->session, end_drag{ *token, cancel });
  }

  void
  clusters (drag_phase phase, double number)
  {
    if (phase == drag_phase::begin)
      drag = context.actions.begin (context.editor.id (), id);
    else if (phase == drag_phase::update)
      {
        auto p = context.find<params> (id);
        const int n = int (std::lround (number));
        if (!drag || !p || p->n == n)
          return;
        p->n = n;
        p->source = {};
        p->target = {};
        context.actions.send (drag->session, replace_settings{ id, *p, drag });
      }
    else
      finish (phase == drag_phase::cancel);
  }

  void
  acquire (bool source)
  {
    const auto before = context.find<params> (id);
    if (!before)
      return;
    pending = std::make_shared<const edit_session::snapshot> (
        context.editor.current ());
    const auto receive = [this, source, weak = std::weak_ptr (pending)] (
                             std::optional<mapping_palette> palette)
      {
        const auto ticket = weak.lock ();
        if (!ticket)
          return;
        pending.reset ();
        if (!palette || *ticket != context.editor.current ())
          return;
        auto p = context.find<params> (id);
        if (!p)
          return;
        (source ? p->source : p->target) = std::move (*palette);
        auto *store = context.preferences;
        const auto result = context.actions.send (context.editor.id (),
                                                  replace_settings{ id, *p });
        if (source && store && result != action_result::rejected)
          _remember (*store, *p);
      };
    if (request)
      return request (id, *pending, before->n, receive);
    if (cancel)
      cancel ();
    cancel = context.analyze (
        id, measurement_grid::native, _palette,
        [receive] (const typed_settings *result)
          {
            receive (result
                         ? std::optional (result->as<palette_result> ().first)
                         : std::nullopt);
          });
  }
};

panel_content
_panel (const panel_context &context, instance_id id, palette_request request,
        bool quick)
{
  auto panel = field_panel (context, id, quick);
  auto s = std::make_shared<controls> (context, id, std::move (request),
                                       present (context.find<params> (id)));
  bauhaus::set_change (panel.primary, [s] (drag_phase phase, double value)
                         { s->clusters (phase, value); });
  panel.unbind = [s, unbind = std::move (panel.unbind)]
    {
      s->links.clear ();
      s->resize = {};
      if (s->cancel)
        s->cancel ();
      s->pending.reset ();
      s->finish (true);
      unbind ();
    };
  if (quick)
    return panel;

  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *buttons = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
  gtk_box_set_homogeneous (buttons, true);
  for (int i = 0; i < 2; ++i)
    {
      const auto *label
          = i == 0 ? _ ("source clusters:") : _ ("target clusters:");
      auto *title = gtk_label_new (label);
      gtk_label_set_xalign (GTK_LABEL (title), 0);
      gtk_box_append (box, title);
      auto *grid = drawing_area (
          label, 1, 1,
          [s, i] (const paint_context &ctx)
            {
              _draw (ctx, i == 0 ? s->value.source : s->value.target,
                     s->value.n);
            });
      s->grids[i] = grid;
      gtk_box_append (box, grid);
      auto *button = gtk_button_new_with_label (
          i == 0 ? _ ("acquire as source") : _ ("acquire as target"));
      gtk_label_set_ellipsize (
          GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
          PANGO_ELLIPSIZE_START);
      gtk_widget_set_tooltip_text (
          button, i == 0 ? _ ("analyze this image as a source image")
                         : _ ("analyze this image as a target image"));
      gtk_widget_set_sensitive (button, s->request || context.analyze);
      if (s->request || context.analyze)
        s->links.push_back (
            gtk::connect (button, "clicked", [s, i] { s->acquire (i == 0); }));
      gtk_box_append (buttons, button);
    }
  s->links.push_back (
      gtk::connect (s->grids[0], "resize",
                    [s] (GtkDrawingArea *, int w, int h)
                      {
                        if (h != w / 3)
                          s->resize = gtk::idle (
                              [s, w]
                                {
                                  for (auto *grid : s->grids)
                                    gtk_drawing_area_set_content_height (
                                        GTK_DRAWING_AREA (grid), w / 3);
                                });
                      }));
  gtk_box_append (box, GTK_WIDGET (buttons));
  gtk_box_prepend (GTK_BOX (panel.widget), GTK_WIDGET (box));
  panel.refresh
      = [s, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      if (s->pending && *s->pending != s->context.editor.current ())
        {
          s->pending.reset ();
          if (s->cancel)
            s->cancel ();
        }
      s->value = item.params.as<params> ();
      for (auto *grid : s->grids)
        gtk_widget_queue_draw (grid);
    };
  return panel;
}
}

panel_content
colormapping_panel (const panel_context &context, instance_id id,
                    palette_request request)
{
  return _panel (context, id, std::move (request), false);
}

panel_content
colormapping_panel (const panel_context &context, instance_id id)
{
  return colormapping_panel (context, id, {});
}

panel_content
colormapping_quick (const panel_context &context, instance_id id)
{
  return _panel (context, id, {}, true);
}
}
