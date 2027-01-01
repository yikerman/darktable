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
const setting<bool> visible_marks{
  "ui_last", "colorpicker_display_samples",
  N_ ("display samples on image/vectorscope")
};
const setting<bool> restrict_scope{ "ui_last",
                                    "colorpicker_restrict_histogram",
                                    N_ ("restrict scope to selection") };
const setting<bool> large_patch{ "ui_last", "colorpicker_large",
                                 N_ ("click to (un)hide large color patch") };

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

  const std::array<float, 3> &
  swatch (unsigned stat) const
  {
    return _stat (codes, stat);
  }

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
    return _ ("◎");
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
  GtkWidget *button{}, *add{}, *large{}, *hovered{};
  GtkBox *saved_rows{};
  GtkCheckButton *display{}, *limit{};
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

  const sample_box *
  primary () const
  {
    if (claim)
      return drag ? &*drag : &rows.front ().selection;
    return room.picker && room.picker->button ? &*room.selection : nullptr;
  }

  bool
  primary_area () const
  {
    return room.picker && room.picker->button
               ? room.picker->extent == sample_extent::area
               : area;
  }

  bool
  wanted () const
  {
    // a native receiver releases its picker while publishing its own edit
    return primary () || (room.selection && !room.picker)
           || std::ranges::any_of (rows.begin () + 1, rows.end (),
                                   [] (const sample_row &row)
                                     { return !row.locked; });
  }

  void
  redraw ()
  {
    if (auto *canvas = room.canvas ())
      gtk_widget_queue_draw (canvas);
  }

  void
  markers ()
  {
    const auto stat = gtk_drop_down_get_selected (stat_choice);
    const bool restricted = gtk_check_button_get_active (limit);
    const bool show = gtk_check_button_get_active (display);
    std::vector<scope_point> colors;
    for (const auto &row : rows)
      {
        const bool first = &row == &rows.front ();
        if (!row.result || (first ? !restricted || primary_area () : !show))
          continue;
        using enum scope_point::role;
        colors.push_back ({ _stat (row.result->codes, stat),
                            row.result->target,
                            first                ? primary
                            : row.row == hovered ? selected
                                                 : live });
      }
    room.graphs->samples (std::move (colors),
                          restricted && claim ? primary () : nullptr);
    redraw ();
  }

  void
  publish ()
  {
    const auto stat = gtk_drop_down_get_selected (stat_choice);
    const auto mode = gtk_drop_down_get_selected (model_choice);
    std::vector<picker_values> working, lab;
    gtk_widget_queue_draw (large);
    for (auto &row : rows)
      {
        gtk_widget_set_hexpand (row.swatch, mode == 8);
        gtk_widget_queue_draw (row.swatch);
        const auto result = row.result ? row.result->text (mode, stat)
                            : &row == &rows.front () && !primary ()
                                ? patch{}.text (mode, stat)
                                : std::string{};
        gtk_label_set_text (row.value, result.c_str ());
        if (row.result && &row != &rows.front ())
          {
            working.push_back (row.result->working);
            lab.push_back (row.result->lab);
          }
      }
    gtk_widget_set_sensitive (add, primary () && !pending
                                       && rows.front ().result.has_value ());
    markers ();
    if (room.modules)
      room.modules->samples (working, lab);
  }

  void
  cancel ()
  {
    if (pending)
      pending->cancel ();
    pending.reset ();
  }

  bool
  frozen (const sample_row &row) const
  {
    return row.locked
           || (&row == &rows.front () && !primary () && room.current ());
  }

  void
  submit ()
  {
    cancel ();
    gtk_widget_set_sensitive (add, false);
    if (!room.view () || !room.current ())
      return;
    const auto frame = room.view ()->accepted ();
    const auto *selected = primary ();
    if (!frame || !room.view ()->current (frame->id)
        || (!selected && rows.size () == 1))
      return;
    const auto photo = room.panel_frame ();
    if (wanted () && (!photo || !photo->scope))
      {
        if (!frame->request->options.scope)
          room.request (room.primary);
        return;
      }
    std::vector<std::optional<pixel_rect>> regions (rows.size ());
    std::vector<std::optional<patch>> result (rows.size ());
    for (std::size_t i = 0; i < rows.size (); ++i)
      {
        if (!frozen (rows[i]))
          {
            const auto bounds
                = tag<space::input> (photo->scope->codes.bounds ());
            regions[i]
                = (i ? rows[i].selection : *selected)
                      .region (unchanged<space::shown> (bounds), bounds);
          }
        // skipped edges retain the last reading on this frame
        if (!regions[i])
          result[i] = rows[i].result;
      }
    pending = workers.submit (
        [photo, regions = std::move (regions), result = std::move (result),
         space = frame->request->closure.root->working] (
            std::stop_token stop) mutable
          {
            for (std::size_t i = 0; i < result.size (); ++i)
              {
                check_canceled (stop);
                if (regions[i])
                  result[i] = _read (*photo->scope, *regions[i], space);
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
    gtk_widget_unset_state_flags (button, GTK_STATE_FLAG_CHECKED);
    publish ();
    submit ();
  }

  void
  reset ()
  {
    cancel ();
    hovered = nullptr;
    while (rows.size () > 1)
      {
        auto *row = rows.back ().row;
        rows.pop_back ();
        gtk_box_remove (saved_rows, row);
      }
    rows.front ().result.reset ();
    stop ();
    gtk_drop_down_set_selected (model_choice, 0);
    gtk_drop_down_set_selected (stat_choice, 0);
    gtk_check_button_set_active (display, false);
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
    rows.front ().result.reset ();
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
                  if (claim)
                    submit ();
                  redraw ();
                  return true;
                }
              const auto &map = frame.map;
              const auto point = map.fraction ({ p.x, p.y });
              if (phase == drag_phase::begin)
                {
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
              const auto next
                  = area ? resize->box (point) : sample_box::point (point);
              const bool changed = !drag || drag->start != next.start
                                   || drag->end != next.end;
              if (phase == drag_phase::end)
                {
                  rows.front ().selection = next;
                  drag.reset ();
                }
              else
                drag = next;
              if (changed)
                {
                  submit ();
                  redraw ();
                }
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
    const auto paint = [lookup] (const paint_context &ctx)
      {
        lookup (
            [&] (state &s, auto it)
              {
                if (it->result)
                  {
                    const auto &rgb = it->result->swatch (
                        gtk_drop_down_get_selected (s.stat_choice));
                    cairo_set_source_rgb (ctx.cr, rgb[0], rgb[1], rgb[2]);
                  }
                else if (it == s.rows.begin () && !s.primary ())
                  cairo_set_source_rgb (ctx.cr, 0, 0, 0);
                else
                  return;
                cairo_paint (ctx.cr);
              });
      };
    auto *swatch = drawing_area (_ ("sample"), 32, 22, paint);
    const auto highlight
        = [weak = weak_from_this (), row = GTK_WIDGET (row)] (bool inside)
      {
        if (auto self = weak.lock (); self && inside != (self->hovered == row))
          {
            self->hovered = inside ? row : nullptr;
            self->markers ();
          }
      };
    const input_handlers hover{ .motion = [highlight] (pointer_sample)
                                  { highlight (true); },
                                .leave = [highlight] { highlight (false); } };
    bind_input (GTK_WIDGET (row), hover);
    gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand (GTK_WIDGET (label), true);
    gtk_box_append (row, swatch);
    gtk_box_append (row, GTK_WIDGET (label));
    const bool first = rows.empty ();
    if (first)
      {
        large = drawing_area (_ ("sample"), 32, 80, paint);
        gtk_widget_set_visible (large,
                                preferences && preferences->get (large_patch));
        gtk_box_prepend (box.get (), large);
        const auto toggle = [weak = weak_from_this ()] (pointer_sample, int)
          {
            if (auto self = weak.lock ())
              {
                const bool visible = !gtk_widget_get_visible (self->large);
                if (self->preferences)
                  self->preferences->set (large_patch, visible);
                self->hovered = nullptr;
                gtk_widget_set_visible (self->large, visible);
                self->redraw ();
              }
            return true;
          };
        for (auto *widget : { swatch, large })
          {
            gtk_widget_set_tooltip_text (widget, _ (large_patch.label));
            auto handlers = widget == large ? hover : input_handlers{};
            handlers.any_press = toggle;
            bind_input (widget, std::move (handlers));
          }
        gtk_box_append (row, add);
      }
    else
      {
        auto *lock = gtk_toggle_button_new ();
        gtk_button_set_icon_name (GTK_BUTTON (lock),
                                  "changes-prevent-symbolic");
        gtk_widget_set_tooltip_text (lock, _ ("lock sample"));
        gtk_widget_set_tooltip_text (
            swatch,
            _ ("hover to highlight sample on canvas,\nclick to lock sample"));
        bind_input (swatch,
                    { .press = [lock = gtk::weak (GTK_TOGGLE_BUTTON (lock))] (
                                   pointer_sample)
                        {
                          if (lock)
                            gtk_toggle_button_set_active (
                                lock.get (),
                                !gtk_toggle_button_get_active (lock.get ()));
                          return true;
                        } });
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
                             if (s.hovered == row)
                               s.hovered = nullptr;
                             s.rows.erase (it);
                             gtk_box_remove (s.saved_rows, row);
                             s.publish ();
                             s.submit ();
                           });
                   });
      }
    rows.push_back ({ selection, GTK_WIDGET (row), swatch, label });
    gtk_box_append (first ? box.get () : saved_rows, GTK_WIDGET (row));
  }

  void
  build ()
  {
    auto *header = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
    button = bauhaus::picker_button (_ ("pick color from image"));
    gtk_widget_set_tooltip_text (
        button, _ ("pick color from image\nctrl+click or "
                   "right-click to select an area\n"
                   "ctrl+click on canvas to switch between point/area"));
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
        gtk_widget_set_hexpand (GTK_WIDGET (widget), true);
        gtk_widget_set_tooltip_text (GTK_WIDGET (widget), _ (key.label));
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
    stat_choice = choice (stats, statistic);
    model_choice = choice (models, model);
    add = gtk_button_new_from_icon_name ("list-add-symbolic");
    gtk_widget_set_tooltip_text (add, _ ("add sample"));
    links.push_back (gtk::connect (add, "clicked",
                                   [this]
                                     {
                                       append (*primary ());
                                       rows.back ().result
                                           = rows.front ().result;
                                       publish ();
                                       submit ();
                                     }));
    gtk_box_append (header, button);
    gtk_box_append (box.get (), GTK_WIDGET (header));
    append ({ { .5, .5 }, { .5, .5 } });
    gtk_box_append (box.get (), gtk_label_new (_ ("live samples")));
    saved_rows = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
    gtk_box_append (box.get (), GTK_WIDGET (saved_rows));
    const auto option = [this] (const setting<bool> &key)
      {
        auto *control = GTK_CHECK_BUTTON (gtk_check_button_new ());
        auto *text = gtk_label_new (_ (key.label));
        gtk_label_set_ellipsize (GTK_LABEL (text), PANGO_ELLIPSIZE_MIDDLE);
        gtk_check_button_set_child (control, text);
        gtk_widget_set_tooltip_text (GTK_WIDGET (control), _ (key.label));
        gtk_check_button_set_active (control,
                                     preferences && preferences->get (key));
        links.push_back (gtk::connect (
            control, "toggled",
            [this, control, &key]
              {
                if (preferences)
                  preferences->set (
                      key, bool (gtk_check_button_get_active (control)));
                markers ();
              }));
        gtk_box_append (box.get (), GTK_WIDGET (control));
        return control;
      };
    display = option (visible_marks);
    limit = option (restrict_scope);
    publish ();
    links.push_back (gtk::connect (box.get (), "unmap",
                                   [this]
                                     {
                                       hovered = nullptr;
                                       if (claim)
                                         stop ();
                                       else
                                         markers ();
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
    const auto *selection = primary ();
    if (!selection
        && (rows.size () == 1
            || (!hovered && !gtk_check_button_get_active (display))))
      return;
    const auto bounds = GRAPHENE_RECT_INIT (
        0, 0, float (gtk_widget_get_width (room.canvas ())),
        float (gtk_widget_get_height (room.canvas ())));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &bounds);
    const auto stat = gtk_drop_down_get_selected (stat_choice);
    for (const auto &entry : rows)
      {
        const bool first = &entry == &rows.front ();
        const bool highlighted = entry.row == hovered;
        if (first ? !selection
                  : !highlighted && !gtk_check_button_get_active (display))
          continue;
        const auto &selected = first ? *selection : entry.selection;
        draw_sample (cr, frame.map, selected,
                     first ? primary_area () : selected.start != selected.end,
                     first, highlighted,
                     entry.result ? &entry.result->swatch (stat) : nullptr);
      }
    cairo_destroy (cr);
  }
};

void
draw_sample (cairo_t *cr, const canvas_transform &map, const sample_box &box,
             bool area, bool primary, bool highlighted,
             const std::array<float, 3> *swatch)
{
  const auto position = [&] (pixel_point p)
    {
      const auto pt = map.forward (box.position (p, map.bounds));
      return pixel_point{ std::floor (pt.x) + .5, std::floor (pt.y) + .5 };
    };
  const auto a = position (box.start), b = position (box.end);
  const double half = swatch ? std::round (.5 * map.scale) : 0;
  const double size = std::max (4., half) * (highlighted ? 2 : 1);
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
      const double radius = (primary ? 4 : 5) * size;
      if (primary)
        cairo_arc (cr, a.x, a.y, radius, 0, 2 * G_PI);
      cairo_move_to (cr, a.x - radius, a.y);
      cairo_rel_line_to (cr, 2 * radius, 0);
      cairo_move_to (cr, a.x, a.y - radius);
      cairo_rel_line_to (cr, 0, 2 * radius);
    }
  cairo_set_source_rgba (cr, 0, 0, 0, .4);
  cairo_set_line_width (cr, highlighted ? 6 : 3);
  cairo_stroke_preserve (cr);
  if (area && !primary && !highlighted)
    {
      const double dash = 4.;
      cairo_set_dash (cr, &dash, 1, 0);
    }
  cairo_set_line_width (cr, highlighted ? 2 : 1);
  cairo_set_source_rgba (cr, 1, 1, 1, .8);
  cairo_stroke (cr);
  if (!area && swatch)
    {
      if (!highlighted && half >= 4)
        cairo_rectangle (cr, a.x - half, a.y, 2 * half, 2 * half);
      else
        cairo_arc (cr, a.x, a.y, size, 0, 2 * G_PI);
      const auto &[r, g, b] = *swatch;
      cairo_set_source_rgb (cr, r, g, b);
      cairo_fill (cr);
    }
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
  return data->wanted ();
}
bool
screen_picker::busy () const
{
  return data->pending.has_value ();
}
void
darkroom::reset_color_picker ()
{
  color_picker ();
  samples->reset ();
}
void
screen_picker::reset ()
{
  data->reset ();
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
    if (!data->frozen (row))
      row.result.reset ();
  data->publish ();
}
void
screen_picker::draw (GtkSnapshot *snapshot, const canvas_frame &frame)
{
  data->draw (snapshot, frame);
}
}
