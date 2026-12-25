/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/chart/editor.h"
#include "core/work_queue.h"
#include "runtime/frame_output.h"
#include "session/chart/tool.h"
#include "ui/bauhaus/controls.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/presenter.hpp"
#include "ui/gui/workspace.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt::chart
{
namespace
{
struct report
{
  calibration raw;
  std::optional<calibration> correction;
  std::vector<difference> errors;
};

struct result
{
  document doc;
  std::optional<report> measurements;
  std::string error;
};

struct row
{
  std::array<std::string, 6> fields;
  float cie76, cie2000;
};

const row &
_row (gconstpointer item)
{
  return *static_cast<const row *> (
      g_object_get_data (G_OBJECT (item), "dt-row"));
}

GtkWidget *
_table (GListStore *rows)
{
  auto *sorted = gtk_sort_list_model_new (G_LIST_MODEL (rows), nullptr);
  auto *view = GTK_COLUMN_VIEW (gtk_column_view_new (
      GTK_SELECTION_MODEL (gtk_no_selection_new (G_LIST_MODEL (sorted)))));
  gtk_sort_list_model_set_sorter (sorted, gtk_column_view_get_sorter (view));
  const char *titles[]{ _ ("patch"),         _ ("RGB"),   _ ("Lab source"),
                        _ ("Lab reference"), _ ("ΔE 76"), _ ("ΔE 00") };
  for (unsigned i = 0; i < std::size (titles); ++i)
    {
      auto *factory = gtk_signal_list_item_factory_new ();
      g_signal_connect (
          factory, "setup",
          G_CALLBACK (+[] (GtkListItemFactory *, GtkListItem *item, gpointer)
                        {
                          auto *label = gtk_label_new (nullptr);
                          gtk_label_set_xalign (GTK_LABEL (label), 0);
                          gtk_widget_add_css_class (label, "monospace");
                          gtk_list_item_set_child (item, label);
                        }),
          nullptr);
      g_signal_connect (
          factory, "bind",
          G_CALLBACK (
              +[] (GtkListItemFactory *, GtkListItem *item, gpointer index)
                {
                  const auto &data = _row (gtk_list_item_get_item (item));
                  gtk_label_set_text (
                      GTK_LABEL (gtk_list_item_get_child (item)),
                      data.fields[GPOINTER_TO_UINT (index)].c_str ());
                }),
          GUINT_TO_POINTER (i));
      auto *column = gtk_column_view_column_new (titles[i], factory);
      auto *sort = gtk_custom_sorter_new (
          [] (gconstpointer a, gconstpointer b, gpointer data)
            {
              const auto i = GPOINTER_TO_UINT (data);
              const auto &u = _row (a), &v = _row (b);
              if (i < 4)
                return u.fields[i].compare (v.fields[i]);
              const auto d
                  = i == 4 ? u.cie76 - v.cie76 : u.cie2000 - v.cie2000;
              return int (d > 0) - int (d < 0);
            },
          GUINT_TO_POINTER (i), nullptr);
      gtk_column_view_column_set_sorter (column, GTK_SORTER (sort));
      g_object_unref (sort);
      gtk_column_view_column_set_expand (column, true);
      gtk_column_view_append_column (view, column);
      g_object_unref (column);
    }
  auto *scroll = gtk_scrolled_window_new ();
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                 GTK_WIDGET (view));
  return scroll;
}

void
_button (GtkBox *box, const char *text, std::function<void ()> action)
{
  auto *button = gtk_button_new_with_label (text);
  using handler = std::function<void ()>;
  g_signal_connect_data (
      button, "clicked",
      G_CALLBACK (+[] (GtkButton *, handler *run) { (*run) (); }),
      new handler (std::move (action)), [] (gpointer p, GClosure *)
        { delete static_cast<handler *> (p); }, G_CONNECT_DEFAULT);
  gtk_box_append (box, button);
}

struct pane
{
  GtkWidget *overlay = gtk_overlay_new ();
  GtkPicture *picture = GTK_PICTURE (gtk_picture_new ());
  GtkWidget *area = nullptr;
  std::optional<sheet> *page;
  quad starting{};
  unsigned selected = 0;

  canvas_transform
  mapping () const
  {
    const auto r = page->value ().rgb.bounds ();
    const double w = gtk_widget_get_width (area),
                 h = gtk_widget_get_height (area);
    const auto scale = std::min (w / r.width, h / r.height);
    return {
      r, {}, { .5 * (w - scale * r.width), .5 * (h - scale * r.height) }, scale
    };
  }

  void
  refresh ()
  {
    if (!*page)
      {
        gtk_picture_set_paintable (picture, nullptr);
        return;
      }
    const auto &rgb = page->value ().rgb;
    const auto target = bind_target (
        { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 203 });
    auto *texture
        = frame_texture ({ rgb, target, {}, DT_COLORSPACE_LIN_REC709 });
    gtk_picture_set_paintable (picture, GDK_PAINTABLE (texture));
    g_object_unref (texture);
    gtk_widget_queue_draw (area);
  }

  void
  paint (cairo_t *cr, const layout &pattern) const
  {
    if (!*page)
      return;
    const auto &sheet = page->value ();
    const auto view = mapping ();
    cairo_translate (cr, view.origin.x, view.origin.y);
    const double w = view.bounds.width * view.scale,
                 h = view.bounds.height * view.scale;
    const auto draw = [&] (const quad &q)
      {
        cairo_move_to (cr, q[0].x * w, q[0].y * h);
        for (int i = 1; i < 4; ++i)
          cairo_line_to (cr, q[i].x * w, q[i].y * h);
        cairo_close_path (cr);
      };
    const auto &corners = sheet.corners;
    draw (corners);
    for (const auto &mark : pattern.marks)
      draw (project (corners, mark));
    for (const auto &patch : pattern.cells)
      draw (
          project (corners, sample_box (patch, pattern.margin, sheet.shrink)));
    cairo_set_line_width (cr, 3);
    cairo_set_source_rgba (cr, 0, 0, 0, .7);
    cairo_stroke_preserve (cr);
    cairo_set_line_width (cr, 1);
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_stroke (cr);
    for (const auto &p : corners)
      {
        cairo_arc (cr, p.x * w, p.y * h, 6, 0, 2 * G_PI);
        cairo_set_source_rgb (cr, 1, .65, .1);
        cairo_fill (cr);
      }
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    auto &corners = page->value ().corners;
    const auto view = mapping ();
    const double w = view.bounds.width * view.scale,
                 h = view.bounds.height * view.scale;
    const auto x = p.x - view.origin.x, y = p.y - view.origin.y;
    if (phase == drag_phase::begin)
      {
        starting = corners;
        selected = std::ranges::min_element (
                       corners, {}, [&] (auto v)
                         { return std::hypot (v.x * w - x, v.y * h - y); })
                   - corners.begin ();
      }
    if (phase == drag_phase::cancel)
      corners = starting;
    else
      {
        auto proposed = corners;
        proposed[selected]
            = { std::clamp (x / w, 0., 1.), std::clamp (y / h, 0., 1.) };
        try
          {
            project (proposed, unit);
            corners = proposed;
          }
        catch (const std::invalid_argument &)
          {
          }
      }
    gtk_widget_queue_draw (area);
  }
};

struct editor
{
  GtkWindow *window;
  GtkWidget *body;
  GtkLabel *status;
  GtkCheckButton *lab_pfm;
  GtkWidget *name, *description;
  GListStore *rows = g_list_store_new (GTK_TYPE_STRING_OBJECT);
  result current;
  pane source{ .page = &current.doc.source },
      reference{ .page = &current.doc.reference };
  GtkWidget *sizing[2]{};
  unsigned limit = 24;
  work_queue workers;
  std::optional<job<result>> task;
  guint timer = 0;

  void
  report_message (const char *text)
  {
    gtk_label_set_text (status, text);
  }

  void
  refresh ()
  {
    source.refresh ();
    reference.refresh ();
    gtk_widget_set_visible (reference.overlay,
                            current.doc.reference.has_value ());
    for (int i = 0; i < 2; ++i)
      {
        const auto &s = i ? current.doc.reference : current.doc.source;
        gtk_widget_set_sensitive (sizing[i], bool (s));
        bauhaus::set_value (sizing[i], s ? s->shrink : 1.);
      }
    gtk_editable_set_text (GTK_EDITABLE (name), current.doc.name.c_str ());
    gtk_editable_set_text (GTK_EDITABLE (description),
                           current.doc.description.c_str ());
    g_list_store_remove_all (rows);
    if (!current.measurements)
      {
        report_message (current.error.empty ()
                            ? _ ("choose an image, chart layout and reference")
                            : current.error.c_str ());
        return;
      }
    const auto &data = *current.measurements;
    double sum = 0, worst = 0;
    auto format = [] (const lab &p)
      { return std::format ("{:.2f}  {:.2f}  {:.2f}", p[0], p[1], p[2]); };
    for (std::size_t i = 0; i < data.raw.patches.size (); ++i)
      {
        const auto &p = data.raw.patches[i];
        const auto &d = data.errors[i];
        sum += d.cie2000;
        worst = std::max (worst, double (d.cie2000));
        auto *item = gtk_string_object_new (p.name.c_str ());
        auto *r
            = new row{ { p.name,
                         std::format ("{:.0f} {:.0f} {:.0f}", d.rgb[0] * 255,
                                      d.rgb[1] * 255, d.rgb[2] * 255),
                         format (p.source), format (p.reference),
                         std::format ("{:.3f}", d.cie76),
                         std::format ("{:.3f}", d.cie2000) },
                       d.cie76,
                       d.cie2000 };
        g_object_set_data_full (G_OBJECT (item), "dt-row", r, [] (gpointer p)
                                  { delete static_cast<row *> (p); });
        g_list_store_append (rows, item);
        g_object_unref (item);
      }
    char *message = g_strdup_printf (
        _ ("%s - %zu patches - average ΔE 00 %.3f - maximum %.3f"),
        data.correction ? _ ("calibrated") : _ ("measured"),
        data.errors.size (), sum / data.errors.size (), worst);
    report_message (message);
    g_free (message);
  }

  void
  update (std::function<void (document &)> change = {}, bool calibrate = false)
  {
    if (task)
      return;
    auto doc = current.doc;
    doc.name = gtk_editable_get_text (GTK_EDITABLE (name));
    doc.description = gtk_editable_get_text (GTK_EDITABLE (description));
    task = workers.submit (
        [doc = std::move (doc), change = std::move (change), calibrate,
         limit = limit] (std::stop_token stop) mutable
          {
            if (change)
              change (doc);
            check_canceled (stop);
            result value{ std::move (doc), {}, {} };
            try
              {
                auto raw = measure (value.doc);
                std::optional<calibration> correction;
                if (calibrate)
                  correction = fit (raw, limit);
                check_canceled (stop);
                auto errors
                    = differences (raw, correction ? &*correction : nullptr);
                value.measurements.emplace (std::move (raw),
                                            std::move (correction),
                                            std::move (errors));
              }
            catch (const std::invalid_argument &e)
              {
                value.error = e.what ();
              }
            return value;
          });
    gtk_widget_set_sensitive (body, false);
    report_message (_ ("measuring chart"));
    timer = g_timeout_add (
        10,
        +[] (gpointer data) -> gboolean
          {
            auto &s = *static_cast<editor *> (data);
            const auto status = s.task->status ();
            if (status == job_status::accepted
                || status == job_status::running)
              return G_SOURCE_CONTINUE;
            auto task = std::exchange (s.task, {});
            s.timer = 0;
            gtk_widget_set_sensitive (s.body, true);
            try
              {
                s.current = task->get ();
                s.refresh ();
              }
            catch (const std::exception &error)
              {
                s.report_message (error.what ());
              }
            return G_SOURCE_REMOVE;
          },
        this);
  }

  void
  choose (file kind, const char *title)
  {
    const bool lab = gtk_check_button_get_active (lab_pfm);
    choose_files (
        body, file_choice::open, title,
        [this, kind, lab] (file_reply reply)
          {
            if (!reply.error.empty ())
              report_message (reply.error.c_str ());
            else if (!reply.paths.empty ())
              update ([kind, path = reply.paths.front (), lab] (document &doc)
                        { load (doc, kind, path, lab); });
          });
  }

  void
  publish (bool fitted)
  {
    if (!current.measurements || (fitted && !current.measurements->correction))
      return report_message (
          _ ("measure the chart and fit a calibration first"));
    auto data = fitted ? *current.measurements->correction
                       : current.measurements->raw;
    data.name = gtk_editable_get_text (GTK_EDITABLE (name));
    data.description = gtk_editable_get_text (GTK_EDITABLE (description));
    choose_files (body, file_choice::save, _ ("save chart data"),
                  [this, data = std::move (data)] (file_reply reply)
                    {
                      if (!reply.error.empty ())
                        return report_message (reply.error.c_str ());
                      if (reply.paths.empty ())
                        return;
                      try
                        {
                          save (data, reply.paths.front ());
                          report_message (_ ("chart data saved"));
                        }
                      catch (const std::exception &error)
                        {
                          report_message (error.what ());
                        }
                    });
  }

  void
  attach (pane &p, const char *label, GtkBox *images, GtkBox *side, int index)
  {
    gtk_picture_set_content_fit (p.picture, GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink (p.picture, true);
    gtk_overlay_set_child (GTK_OVERLAY (p.overlay), GTK_WIDGET (p.picture));
    gtk_widget_set_hexpand (p.overlay, true);
    gtk_widget_set_vexpand (p.overlay, true);
    gtk_box_append (images, p.overlay);
    p.area = drawing_area (label, 64, 64,
                           [this, &p] (const paint_context &ctx)
                             {
                               try
                                 {
                                   p.paint (ctx.cr, current.doc.pattern);
                                 }
                               catch (const std::invalid_argument &)
                                 {
                                 }
                             });
    gtk_widget_set_focusable (p.area, true);
    gtk_overlay_add_overlay (GTK_OVERLAY (p.overlay), p.area);
    bind_input (p.area,
                { .drag = [this, &p] (drag_phase phase, pointer_sample sample)
                    {
                      if (!*p.page || task)
                        return;
                      gtk_widget_grab_focus (p.area);
                      p.drag (phase, sample);
                      if (phase == drag_phase::end)
                        update ();
                    } });
    auto *slider
        = bauhaus::slider (index ? _ ("reference inset") : _ ("source inset"),
                           { 0, 3, .05, 1, 2 }, 1,
                           [this, &p] (drag_phase phase, double v)
                             {
                               if (!*p.page || task)
                                 return;
                               p.page->value ().shrink = v;
                               gtk_widget_queue_draw (p.area);
                               if (phase == drag_phase::end)
                                 update ();
                             });
    gtk_box_append (side, sizing[index] = slider);
  }

  void
  close ()
  {
    if (timer)
      g_source_remove (std::exchange (timer, 0));
    if (task)
      task->cancel ();
    cancel_dialog (body);
  }

  explicit editor (GtkApplication *app, bool lab)
  {
    window = open_window (app, "darktable-chart");
    auto *paned = GTK_PANED (gtk_paned_new (GTK_ORIENTATION_VERTICAL));
    auto shell = show_workspace (window, GTK_WIDGET (paned));
    shell.show_sidebar (shell.left, false);
    body = gtk_window_get_child (window);
    auto *images = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
    gtk_box_set_homogeneous (images, true);
    gtk_paned_set_start_child (paned, GTK_WIDGET (images));
    gtk_paned_set_end_child (paned, _table (rows));
    gtk_paned_set_position (paned, 400);
    status = GTK_LABEL (gtk_label_new (nullptr));
    gtk_label_set_ellipsize (status, PANGO_ELLIPSIZE_END);
    gtk_box_append (shell.bottom, GTK_WIDGET (status));

    auto file_button = [&] (const char *text, file slot)
      {
        _button (shell.toolbar, text,
                 [this, text, slot] { choose (slot, text); });
      };
    file_button (_ ("source image"), file::image);
    file_button (_ ("chart layout"), file::pattern);
    file_button (_ ("IT8 reference"), file::colors);
    file_button (_ ("reference image"), file::reference);
    lab_pfm = GTK_CHECK_BUTTON (
        gtk_check_button_new_with_label (_ ("open PFM as Lab")));
    gtk_check_button_set_active (lab_pfm, lab);
    gtk_box_append (shell.toolbar, GTK_WIDGET (lab_pfm));
    auto *side = shell.right;
    auto entry = [&] (const char *title)
      {
        auto *field = gtk_entry_new ();
        gtk_entry_set_placeholder_text (GTK_ENTRY (field), title);
        gtk_accessible_update_property (
            GTK_ACCESSIBLE (field), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
        gtk_box_append (side, field);
        return field;
      };
    name = entry (_ ("calibration name"));
    description = entry (_ ("description"));
    auto *tip = gtk_label_new (
        _ ("drag the four chart corners to align the sampling boxes"));
    gtk_label_set_wrap (GTK_LABEL (tip), true);
    gtk_box_append (side, tip);
    attach (source, _ ("source image"), images, side, 0);
    attach (reference, _ ("reference image"), images, side, 1);
    _button (side, _ ("reset corners"),
             [this]
               {
                 if (current.doc.source)
                   current.doc.source->corners = unit;
                 if (current.doc.reference)
                   current.doc.reference->corners = unit;
                 update ();
               });
    gtk_box_append (
        side, bauhaus::slider (_ ("maximum patches"), { 3, 49, 1, 24, 0 }, 24,
                               [this] (drag_phase phase, double value)
                                 {
                                   if (phase != drag_phase::end)
                                     return;
                                   limit = unsigned (std::lround (value));
                                   if (current.measurements
                                       && current.measurements->correction)
                                     update ({}, true);
                                 }));
    _button (side, _ ("fit calibration"), [this] { update ({}, true); });
    _button (side, _ ("save measurements"), [this] { publish (false); });
    _button (side, _ ("save calibration"), [this] { publish (true); });
    refresh ();
    g_signal_connect (
        window, "unmap",
        G_CALLBACK (+[] (GtkWidget *, editor *s) { s->close (); }), this);
  }
};
}

GtkWindow *
open_editor (GtkApplication *app, std::vector<std::filesystem::path> files,
             bool lab_pfm)
{
  auto *state = new editor (app, lab_pfm);
  g_object_set_data_full (G_OBJECT (state->window), "dt-chart", state,
                          [] (gpointer data)
                            { delete static_cast<editor *> (data); });
  gtk_window_present (state->window);
  if (!files.empty ())
    state->update ([files = std::move (files), lab_pfm] (document &doc)
                     { doc = open (files, lab_pfm); });
  return state->window;
}
}
