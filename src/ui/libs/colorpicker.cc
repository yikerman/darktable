/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_picker_labels_cpu.h"
#include "runtime/point.h"
#include "ui/bauhaus/controls.h"
#include "ui/libs/scopes.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/inspection.hpp"

#include <algorithm>
#include <format>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
const setting<int> model{
  "ui_last", "colorpicker_model", N_ ("color model"), 0, 0, 8
};
const setting<int> statistic{
  "ui_last", "colorpicker_mode", N_ ("statistic"), 0, 0, 2
};
const setting<bool> visible_marks{ "ui_last", "colorpicker_display_samples",
                                   N_ ("display samples on image"), true };

const auto &
_stat (const auto &value, unsigned choice)
{
  return choice == 0   ? value.mean
         : choice == 1 ? value.minimum
                       : value.maximum;
}

struct patch
{
  bound_target target;
  picker_values codes, light, lab;

  std::optional<device_values> device{};
  std::array<std::array<float, 9>, 3> labels{};
  picker_values working{};

  void
  project (dt_colorspaces_color_profile_type_t space)
  {
    // the curve shows the three encoded statistics, even for a locked sample
    auto swatches = image_buffer::allocate (
        { 0, 0, 3, 1 }, { color_model::rgb, channel_role::padding });
    for (int i = 0; i < 3; ++i)
      {
        const auto &rgb = _stat (codes, i);
        for (int c = 0; c < 3; ++c)
          swatches (i, 0, c) = rgb[c];
        swatches (i, 0, 3) = 1;
      }
    const auto values = scope_linear ({ swatches, target }, space);
    const auto color = [&] (int i)
      {
        return std::array{ values (i, 0, 0), values (i, 0, 1),
                           values (i, 0, 2) };
      };
    working = { color (0), color (1), color (2) };
  }

  std::string
  text (unsigned mode, unsigned stat) const
  {
    const auto &rgb = _stat (codes, stat);
    const auto channel
        = [&] (int c) { return int (std::round (255 * rgb[c])); };
    if (mode == 0)
      return std::format ("{}   {}   {}", channel (0), channel (1),
                          channel (2));
    if (mode == 1)
      {
        const auto &v = _stat (light, stat);
        return std::format ("{:.1f}%   {:.1f}%   {:.1f}%", v[0] * 100,
                            v[1] * 100, v[2] * 100);
      }
    if (mode == 2)
      {
        const auto &v = _stat (lab, stat);
        return std::format ("{:.2f}   {:.2f}   {:.2f}", v[0], v[1], v[2]);
      }
    if (mode >= 3 && mode <= 5)
      {
        const auto &v = labels.at (stat);
        const auto offset = mode == 3 ? 6 : mode == 4 ? 0 : 3;
        return std::format ("{:.2f}   {:.2f}   {:.2f}", v[offset],
                            v[offset + 1], v[offset + 2]);
      }
    if (mode == 6)
      return std::format (
          "0x{:02X}{:02X}{:02X}", std::clamp (channel (0), 0, 255),
          std::clamp (channel (1), 0, 255), std::clamp (channel (2), 0, 255));
    if (mode == 7)
      {
        if (!device)
          return _ ("n/a");
        std::string value;
        for (int i = 0; i < device->channels; ++i)
          value += std::format ("{}{:.1f}%", i ? "  " : "",
                                100 * _stat (*device, stat)[i]);
        return value;
      }
    return {};
  }
};

patch
_read (const scope_image &frame, pixel_rect area,
       dt_colorspaces_color_profile_type_t space)
{
  const scope_image sample{ frame.codes.crop (area), frame.target };
  const auto read = [&] (const image_buffer &pixels)
    {
      auto value = on_host (
          [&] (device_chain &chain)
            {
              return measure (chain, pixels,
                              { measurement_kind::picker,
                                measurement_space::delivery, area });
            });
      return std::get<picker_values> (value.values);
    };
  const auto working = scope_linear (sample, space);
  auto lab = on_host ([&] (device_chain &chain)
                        { return rgb_to_lab (chain, working, space); });
  patch value{ frame.target, read (sample.codes),
               read (scope_primaries (sample)), read (lab),
               pick_device (frame, area) };
  Halide::Runtime::Buffer<float, 2> input (6, 3),
      output (value.labels.front ().data (), 9, 3);
  for (int i = 0; i < 3; ++i)
    {
      const auto &rgb = _stat (value.codes, i);
      const auto &color = _stat (value.lab, i);
      std::copy (rgb.begin (), rgb.end (), &input (0, i));
      std::copy (color.begin (), color.end (), &input (3, i));
    }
  if (dt_hl_picker_labels_cpu (input.raw_buffer (), output.raw_buffer ()))
    throw std::runtime_error (_ ("could not convert the sampled color"));
  return value;
}

struct sample_row
{
  sample_box selection;
  GtkWidget *row, *swatch;
  GtkLabel *value;
  std::optional<patch> result{};
  bool locked = false;
};
}

struct screen_picker::state : std::enable_shared_from_this<state>
{
  darkroom &room;
  work_queue &workers;
  settings_store *preferences;
  gtk::owned<GtkBox> box
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3)));
  GtkDropDown *model_choice{}, *stat_choice{};
  GtkWidget *button{}, *add{};
  GtkCheckButton *display{};
  gtk::connections links;
  std::vector<sample_row> rows;
  std::shared_ptr<canvas_claim> claim{};
  bool area = false, switching = false;
  sample_box alternate;
  std::optional<sample_box> drag{};
  std::optional<sample_drag> resize{};
  std::optional<job<std::vector<std::optional<patch>>>> pending{};
  gtk::wakeup done{ [this] { finish (); } };
  state (darkroom &host, work_queue &queue, settings_store *settings)
      : room (host), workers (queue), preferences (settings)
  {
  }

  void
  redraw ()
  {
    if (auto *canvas = room.canvas ())
      gtk_widget_queue_draw (canvas);
  }

  void
  publish ()
  {
    const auto stat = gtk_drop_down_get_selected (stat_choice);
    std::vector<scope_point> colors;
    std::vector<picker_values> working, lab;
    for (auto &row : rows)
      {
        gtk_widget_queue_draw (row.swatch);
        const auto result
            = row.result ? row.result->text (
                               gtk_drop_down_get_selected (model_choice), stat)
                         : std::string{};
        gtk_label_set_text (row.value, result.c_str ());
        if (!row.result || (&row == &rows.front () && !claim))
          continue;
        colors.push_back (
            { _stat (row.result->codes, stat), row.result->target });
        if (&row != &rows.front ())
          {
            working.push_back (row.result->working);
            lab.push_back (row.result->lab);
          }
      }
    gtk_widget_set_sensitive (add, bool (claim)
                                       && rows.front ().result.has_value ());
    room.graphs->samples (std::move (colors));
    if (room.modules)
      room.modules->samples (working, lab);
    redraw ();
  }

  void
  cancel ()
  {
    if (pending)
      pending->cancel ();
    pending.reset ();
  }

  void
  submit ()
  {
    cancel ();
    if (!room.view ())
      return;
    const auto frame = room.view ()->accepted ();
    if (!frame || !room.view ()->current (frame->id)
        || (!claim && rows.size () == 1))
      return;
    if (!frame->frame->scope)
      {
        if (!frame->request->options.scope)
          room.request (room.primary);
        return;
      }
    const auto &image = *frame->frame->scope;
    const auto bounds = tag<space::input> (image.codes.bounds ());
    std::vector<std::optional<pixel_rect>> regions (rows.size ());
    std::vector<std::optional<patch>> result (rows.size ());
    for (std::size_t i = 0; i < rows.size (); ++i)
      if (rows[i].locked)
        result[i] = rows[i].result;
      else if (i || claim)
        regions[i] = rows[i].selection.region (
            unchanged<space::shown> (bounds), bounds);
    pending = workers.submit (
        [image, regions = std::move (regions), result = std::move (result),
         space = frame->request->closure.root->working] (
            std::stop_token stop) mutable
          {
            for (std::size_t i = 0; i < result.size (); ++i)
              {
                check_canceled (stop);
                if (regions[i])
                  result[i] = _read (image, *regions[i], space);
                if (result[i])
                  result[i]->project (space);
              }
            return std::move (result);
          },
        done.remote ());
  }
  void
  finish ()
  {
    auto work = take_finished (pending);
    if (!work)
      return;
    try
      {
        auto result = work->get ();
        for (std::size_t i = 0; i < rows.size (); ++i)
          rows[i].result = std::move (result[i]);
        publish ();
      }
    catch (const std::exception &error)
      {
        room.report (error.what ());
      }
  }

  void
  stop ()
  {
    claim.reset ();
    drag.reset ();
    rows.front ().result.reset ();
    gtk_widget_unset_state_flags (button, GTK_STATE_FLAG_CHECKED);
    publish ();
    submit ();
  }

  void
  choose (bool box_pick)
  {
    if (area != box_pick)
      std::swap (rows.front ().selection, alternate);
    area = box_pick;
  }

  void
  arm (bool box_pick)
  {
    if (!room.current ())
      return;
    if (claim)
      return stop ();
    choose (box_pick);
    claim = claim_canvas (
        room.canvas (),
        { .drag =
              [this] (drag_phase phase, pointer_sample p,
                      const canvas_frame &frame)
            {
              if (phase == drag_phase::cancel)
                {
                  switching = false;
                  drag.reset ();
                  redraw ();
                  return true;
                }
              const auto &map = frame.map;
              auto point = map.fraction ({ p.x, p.y });
              if (phase == drag_phase::begin)
                {
                  if (point.x < 0 || point.y < 0 || point.x >= 1
                      || point.y >= 1)
                    return false;
                  if (p.modifiers == GDK_CONTROL_MASK)
                    {
                      switching = true;
                      choose (!area);
                      redraw ();
                      submit ();
                      return true;
                    }
                  if (area)
                    resize.emplace (&rows.front ().selection, point,
                                    map.extent (), map.scale * map.grid.scale);
                }
              if (switching)
                {
                  if (phase == drag_phase::end)
                    switching = false;
                  return true;
                }
              point.x = std::clamp (point.x, 0.,
                                    area ? 1. : 1. - .5 / map.bounds.width);
              point.y = std::clamp (point.y, 0.,
                                    area ? 1. : 1. - .5 / map.bounds.height);
              drag = area ? resize->box (point) : sample_box{ point, point };
              if (phase == drag_phase::end)
                {
                  rows.front ().selection = *drag;
                  drag.reset ();
                  submit ();
                }
              redraw ();
              return true;
            },
          .secondary =
              [this] (pointer_sample p, const canvas_frame &frame)
            {
              if (const auto *saved = at ({ p.x, p.y }, frame.map))
                {
                  choose (saved->start != saved->end);
                  rows.front ().selection = *saved;
                }
              else if (area)
                rows.front ().selection = sample_box{};
              else
                return;
              redraw ();
              submit ();
            },
          .key
          = [this] (tool_key key) { return key == tool_key::cancel && area; },
          .ended = [this] { stop (); } });
    gtk_widget_set_state_flags (button, GTK_STATE_FLAG_CHECKED, false);
    claim->set_cursor ("crosshair");
    publish ();
    submit ();
  }

  void
  append (sample_box selection)
  {
    auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
    auto *label = GTK_LABEL (gtk_label_new (nullptr));
    const auto lookup = [weak = weak_from_this (), row] (auto run)
      {
        if (auto self = weak.lock ())
          {
            const auto it = std::ranges::find (self->rows, GTK_WIDGET (row),
                                               &sample_row::row);
            if (it != self->rows.end ())
              run (*self, it);
          }
      };
    auto *swatch = drawing_area (
        _ ("sample"), 32, 22,
        [lookup] (const paint_context &ctx)
          {
            lookup (
                [&] (state &s, auto it)
                  {
                    if (!it->result)
                      return;
                    const auto &rgb
                        = _stat (it->result->codes,
                                 gtk_drop_down_get_selected (s.stat_choice));
                    cairo_set_source_rgb (ctx.cr, rgb[0], rgb[1], rgb[2]);
                    cairo_paint (ctx.cr);
                  });
          });
    gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand (GTK_WIDGET (label), true);
    gtk_box_append (row, swatch);
    gtk_box_append (row, GTK_WIDGET (label));
    if (!rows.empty ())
      {
        auto *lock = gtk_toggle_button_new ();
        gtk_button_set_icon_name (GTK_BUTTON (lock),
                                  "changes-prevent-symbolic");
        gtk_widget_set_tooltip_text (lock, _ ("lock sample"));
        gtk_box_append (row, lock);
        gtk::on (lock, "toggled",
                 [lookup] (GtkToggleButton *button)
                   {
                     lookup (
                         [button] (state &s, auto it)
                           {
                             it->locked
                                 = gtk_toggle_button_get_active (button);
                             s.submit ();
                           });
                   });
        auto *remove = gtk_button_new_from_icon_name ("edit-delete-symbolic");
        gtk_widget_set_tooltip_text (remove, _ ("remove sample"));
        gtk_box_append (row, remove);
        gtk::on (remove, "clicked",
                 [lookup] (GtkButton *)
                   {
                     lookup (
                         [] (state &s, auto it)
                           {
                             auto *row = it->row;
                             s.rows.erase (it);
                             gtk_box_remove (s.box.get (), row);
                             s.publish ();
                             s.submit ();
                           });
                   });
      }
    rows.push_back ({ selection, GTK_WIDGET (row), swatch, label });
    gtk_box_append (box.get (), GTK_WIDGET (row));
  }

  void
  build ()
  {
    auto *header = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
    button = bauhaus::picker_button (_ ("pick color from image"));
    gtk_widget_set_tooltip_text (button,
                                 _ ("pick color from image\nctrl+click or "
                                    "right-click to select an area"));
    links.push_back (gtk::connect (
        button, "clicked",
        [this]
          {
            auto *seat = gdk_display_get_default_seat (
                gtk_widget_get_display (button));
            auto *keyboard = seat ? gdk_seat_get_keyboard (seat) : nullptr;
            arm (keyboard
                 && (gdk_device_get_modifier_state (keyboard)
                     & GDK_CONTROL_MASK));
          }));
    bind_input (button, { .secondary = [this] (pointer_sample) { arm (true); },
                          .capture = true });
    gtk_box_append (header, button);
    const std::array<const char *, 10> models{
      _ ("RGB"), _ ("RGB%"), _ ("Lab"),    _ ("LCh"),  _ ("HSL"),
      _ ("HSV"), _ ("hex"),  _ ("device"), _ ("none"), nullptr
    };
    const std::array<const char *, 4> stats{ _ ("mean"), _ ("min"), _ ("max"),
                                             nullptr };
    auto choice = [&] (const auto &names, const setting<int> &key)
      {
        auto *widget
            = GTK_DROP_DOWN (gtk_drop_down_new_from_strings (names.data ()));
        if (preferences)
          gtk_drop_down_set_selected (widget, preferences->get (key));
        links.push_back (gtk::connect (
            widget, "notify::selected",
            [this, widget, &key]
              {
                if (preferences)
                  preferences->set (key,
                                    int (gtk_drop_down_get_selected (widget)));
                publish ();
              }));
        gtk_box_append (header, GTK_WIDGET (widget));
        return widget;
      };
    model_choice = choice (models, model);
    stat_choice = choice (stats, statistic);
    add = gtk_button_new_from_icon_name ("list-add-symbolic");
    gtk_widget_set_tooltip_text (add, _ ("add sample"));
    links.push_back (gtk::connect (add, "clicked",
                                   [this]
                                     {
                                       append (rows.front ().selection);
                                       rows.back ().result
                                           = rows.front ().result;
                                       publish ();
                                       submit ();
                                     }));
    gtk_widget_set_sensitive (add, false);
    gtk_box_append (header, add);
    gtk_box_append (box.get (), GTK_WIDGET (header));
    append ({ { .5, .5 }, { .5, .5 } });
    display = GTK_CHECK_BUTTON (
        gtk_check_button_new_with_label (_ (visible_marks.label)));
    gtk_check_button_set_active (
        display, !preferences || preferences->get (visible_marks));
    links.push_back (gtk::connect (
        display, "toggled",
        [this]
          {
            if (preferences)
              preferences->set (visible_marks,
                                bool (gtk_check_button_get_active (display)));
            redraw ();
          }));
    gtk_box_append (box.get (), GTK_WIDGET (display));
    links.push_back (gtk::connect (box.get (), "unmap",
                                   [this]
                                     {
                                       if (claim)
                                         stop ();
                                     }));
  }

  const sample_box *
  at (pixel_point widget, const canvas_transform &map) const
  {
    if (!gtk_check_button_get_active (display))
      return nullptr;
    const auto p = map.fraction (widget);
    for (std::size_t i = 1; i < rows.size (); ++i)
      {
        const auto &box = rows[i].selection;
        const auto [a, b] = box;
        if (a == b)
          {
            const auto point = map.forward (box.position (a, map.bounds));
            const double radius = std::max (26., std::round (3. * map.scale));
            if (std::abs (widget.x - point.x) < radius
                && std::abs (widget.y - point.y) < radius)
              return &box;
          }
        else if (p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y)
          return &box;
      }
    return nullptr;
  }

  void
  draw (GtkSnapshot *snapshot, const canvas_frame &frame)
  {
    if (!claim
        && (rows.size () == 1 || !gtk_check_button_get_active (display)))
      return;
    const auto bounds = GRAPHENE_RECT_INIT (
        0, 0, float (gtk_widget_get_width (room.canvas ())),
        float (gtk_widget_get_height (room.canvas ())));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &bounds);
    for (const auto &entry : rows)
      {
        const bool first = &entry == &rows.front ();
        if (first ? !claim : !gtk_check_button_get_active (display))
          continue;
        const auto selected = first && drag ? *drag : entry.selection;
        draw_sample (cr, frame.map, selected,
                     first ? area : selected.start != selected.end, first);
      }
    cairo_destroy (cr);
  }
};

void
draw_sample (cairo_t *cr, const canvas_transform &map, const sample_box &box,
             bool area, bool primary)
{
  const auto position = [&] (pixel_point p)
    {
      const auto pt = map.forward (box.position (p, map.bounds));
      return pixel_point{ std::floor (pt.x) + .5, std::floor (pt.y) + .5 };
    };
  const auto a = position (box.start), b = position (box.end);
  cairo_save (cr);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_SQUARE);
  if (area)
    {
      cairo_rectangle (cr, a.x, a.y, b.x - a.x, b.y - a.y);
      if (primary && box.has_corners ())
        for (double x : { a.x, b.x })
          for (double y : { a.y, b.y })
            cairo_rectangle (cr, x - 5, y - 5, 10, 10);
    }
  else
    {
      const double radius = primary ? 16 : 20;
      if (primary)
        cairo_arc (cr, a.x, a.y, radius, 0, 2 * G_PI);
      cairo_move_to (cr, a.x - radius, a.y);
      cairo_rel_line_to (cr, 2 * radius, 0);
      cairo_move_to (cr, a.x, a.y - radius);
      cairo_rel_line_to (cr, 0, 2 * radius);
    }
  cairo_set_source_rgba (cr, 0, 0, 0, .4);
  cairo_set_line_width (cr, 3);
  cairo_stroke_preserve (cr);
  if (area && !primary)
    {
      const double dash = 4.;
      cairo_set_dash (cr, &dash, 1, 0);
    }
  cairo_set_line_width (cr, 1);
  cairo_set_source_rgba (cr, 1, 1, 1, .8);
  cairo_stroke (cr);
  cairo_restore (cr);
}

const sample_box *
screen_picker::at (pixel_point widget, const canvas_transform &map) const
{
  return data->at (widget, map);
}

screen_picker::screen_picker (darkroom &room, work_queue &workers,
                              settings_store *preferences)
    : data (std::make_shared<state> (room, workers, preferences))
{
  data->build ();
}

screen_picker::~screen_picker ()
{
  data->cancel ();
  unbind_input (data->button);
  data->claim.reset ();
}

GtkWidget *
screen_picker::widget () const
{
  return GTK_WIDGET (data->box.get ());
}
bool
screen_picker::wanted () const
{
  return data->claim || data->rows.size () > 1;
}
bool
screen_picker::busy () const
{
  return data->pending.has_value ();
}
void
screen_picker::refresh ()
{
  data->submit ();
}
void
screen_picker::retire ()
{
  data->cancel ();
  for (auto &row : data->rows)
    if (!row.locked)
      row.result.reset ();
  data->publish ();
}
void
screen_picker::draw (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  data->draw (snapshot, frame);
}
}
