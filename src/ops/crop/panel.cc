/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/tool.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/guides.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
struct named_ratio
{
  const char *label;
  proportion ratio;
};

// from the most square to the least
constexpr named_ratio ratios[]{ { N_ ("square"), { 1, 1 } },
                                { N_ ("10:8 in print"), { 2445, 2032 } },
                                { N_ ("5:4, 4x5, 8x10"), { 5, 4 } },
                                { N_ ("11x14"), { 14, 11 } },
                                { N_ ("45x35, portrait"), { 45, 35 } },
                                { N_ ("8.5x11, letter"), { 110, 85 } },
                                { N_ ("4:3, VGA, TV"), { 4, 3 } },
                                { N_ ("5x7"), { 7, 5 } },
                                { N_ ("ISO 216, DIN 476, A4"),
                                  { 14142136, 10000000 } },
                                { N_ ("3:2, 4x6, 35mm"), { 3, 2 } },
                                { N_ ("16:10, 8x5"), { 16, 10 } },
                                { N_ ("golden cut"), { 16180340, 10000000 } },
                                { N_ ("16:9, HDTV"), { 16, 9 } },
                                { N_ ("widescreen"), { 185, 100 } },
                                { N_ ("1.91:1"), { 1080, 566 } },
                                { N_ ("2:1, Univisium"), { 2, 1 } },
                                { N_ ("CinemaScope"), { 235, 100 } },
                                { N_ ("21:9"), { 237, 100 } },
                                { N_ ("anamorphic"), { 239, 100 } },
                                { N_ ("65:24, XPan"), { 65, 24 } },
                                { N_ ("3:1, panorama"), { 300, 100 } } };

// entries of the menu. the edit stores the proportion itself
constexpr int freehand = 0, original_image = 1, first_ratio = 2;
constexpr int custom = first_ratio + int (std::size (ratios));

int
_entry (const crop_settings &crop)
{
  if (crop.aspect == crop_aspect::free)
    return freehand;
  if (crop.aspect != crop_aspect::fixed)
    return original_image;
  const auto r = reduced (crop.ratio);
  const auto *found
      = std::ranges::find_if (ratios,
                              [r] (const named_ratio &entry)
                                {
                                  const auto named = reduced (entry.ratio);
                                  return r == named || r == named.turned ();
                                });
  return first_ratio + int (found - std::begin (ratios));
}

struct edge_slider
{
  const char *label, *tooltip;
  crop_handle handle;
};
const edge_slider edges[]{
  { N_ ("left"),
    N_ ("the left margin cannot overlap with the right margin"),
    { -1, 0 } },
  { N_ ("right"),
    N_ ("the right margin cannot overlap with the left margin"),
    { 1, 0 } },
  { N_ ("top"),
    N_ ("the top margin cannot overlap with the bottom margin"),
    { 0, -1 } },
  { N_ ("bottom"),
    N_ ("the bottom margin cannot overlap with the top margin"),
    { 0, 1 } }
};

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  operation_frame picture; // see photo_frame
  pixel_rect original;     // its bounds
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  GtkWidget *aspect = nullptr, *ratio = nullptr, *turn = nullptr,
            *tool = nullptr;
  std::array<GtkWidget *, 4> margins{};
  bool attached = true;

  struct change
  {
    gesture token;
    pixel_rect input, start;
    crop_handle handle;
    pixel_point from{}; // of a pointer, in input samples
  };
  std::optional<change> active;
  std::shared_ptr<canvas_claim> claim;
  std::optional<crop_handle> hovered;

  controls (const panel_context &c, instance_id id)
      : context (c), id (id), picture (photo_frame (*c.original)),
        original (picture.bounds)
  {
  }

  // for a control to take input. what follows relies on the instance
  bool
  usable () const
  {
    return attached && context.find (id);
  }
  crop_settings
  current () const
  {
    return present (context.find<crop_settings> (id));
  }
  pixel_rect
  input () const
  {
    return edit_projection (*checked (context.editor.with_instance (id)), id,
                            picture)
        .bounds;
  }

  void
  send (const crop_settings &crop, std::optional<gesture> token = {})
  {
    if (context.actions.send (context.editor.id (),
                              replace_settings{ id, crop, token })
            == action_result::rejected
        && usable ())
      refresh ();
  }

  bool
  begin (crop_handle handle, pixel_rect frame, pixel_point from = {})
  {
    const auto token = context.actions.begin (context.editor.id (), id);
    if (token)
      active = change{ *token, frame, current ().area (frame), handle, from };
    return token.has_value ();
  }

  void
  update (gesture token, pixel_rect input, pixel_rect area)
  {
    auto crop = current ();
    crop.set_area (input, area);
    send (crop, token);
  }

  void
  finish (bool cancel)
  {
    if (const auto ending = std::exchange (active, {}))
      context.actions.send (context.editor.id (),
                            end_drag{ ending->token, cancel });
  }

  void
  slide (const edge_slider &edge, drag_phase phase, double percent)
  {
    if (!usable ())
      return;
    if (phase == drag_phase::begin)
      begin (edge.handle, input ());
    else if (!active)
      return;
    else if (phase != drag_phase::update)
      finish (phase == drag_phase::cancel);
    else
      {
        const auto &[token, frame, start, handle, from] = *active;
        const double part = percent / 100;
        const double dx = handle.x < 0 ? frame.x + part * frame.width - start.x
                                       : frame.x + (1 - part) * frame.width
                                             - (start.x + start.width);
        const double dy = handle.y < 0
                              ? frame.y + part * frame.height - start.y
                              : frame.y + (1 - part) * frame.height
                                    - (start.y + start.height);
        update (token, frame,
                resize_crop (frame, start, handle, dx, dy,
                             crop_ratio (current (), original)));
      }
  }

  void
  refresh ()
  {
    const auto crop = current ();
    bauhaus::set_choice (aspect, _entry (crop));
    gtk_widget_set_sensitive (turn, crop.aspect != crop_aspect::free);
    const auto r = crop_ratio (crop, original);
    const auto shown = r ? reduced (*r) : proportion{};
    gtk_editable_set_text (GTK_EDITABLE (ratio),
                           r ? (std::to_string (shown.width) + ":"
                                + std::to_string (shown.height))
                                   .c_str ()
                             : "");
    gtk_widget_remove_css_class (ratio, "error");
    const double values[]{ crop.left, 1. - crop.right, crop.top,
                           1. - crop.bottom };
    for (std::size_t i = 0; i < margins.size (); ++i)
      if (margins[i])
        bauhaus::set_value (margins[i], 100 * values[i]);
    if (claim)
      claim->redraw ();
  }

  void
  choose (int entry)
  {
    if (!usable ())
      return;
    if (entry == custom)
      return refresh (); // only typing a ratio gets there
    const auto kind = entry == freehand         ? crop_aspect::free
                      : entry == original_image ? crop_aspect::original
                                                : crop_aspect::fixed;
    const auto value = kind == crop_aspect::fixed
                           ? ratios[entry - first_ratio].ratio
                           : proportion{};
    send (choose_aspect (current (), kind, value, input (), original));
  }

  // the canvas

  struct placement
  {
    edit_projection view;
    pixel_rect input, area;
    pixel_point corner;
    double width, height;
  };
  std::optional<placement>
  placed (const canvas_frame &frame) const
  {
    const auto view = project_control (frame, context, id);
    if (!view || !context.find (id))
      return {};
    const auto area = current ().area (view->bounds);
    const auto corner = frame.map.forward (
        view->forward (point_in<space::input>{ area.x - .5, area.y - .5 }));
    return placement{ *view,
                      view->bounds,
                      area,
                      corner,
                      area.width * frame.map.scale,
                      area.height * frame.map.scale };
  }

  static std::optional<crop_handle>
  hit (const placement &p, pointer_sample at)
  {
    return crop_handle_at ({ at.x - p.corner.x, at.y - p.corner.y }, p.width,
                           p.height, 30, p.area == p.input);
  }

  bool
  drag (drag_phase phase, pointer_sample at, const canvas_frame &frame)
  {
    const auto place = placed (frame);
    if (phase == drag_phase::begin)
      {
        if (!place)
          return false;
        const auto handle = hit (*place, at);
        if (!handle)
          return false;
        return begin (
            *handle, place->input,
            place->view.reverse (frame.map.reverse ({ at.x, at.y })));
      }
    if (!active)
      return true;
    if (place && phase != drag_phase::cancel)
      {
        const auto &[token, input, start, handle, from] = *active;
        const auto to
            = place->view.reverse (frame.map.reverse ({ at.x, at.y }));
        const double dx = to.x - from.x, dy = to.y - from.y;
        const bool shift = at.modifiers & GDK_SHIFT_MASK,
                   ctrl = at.modifiers & GDK_CONTROL_MASK;
        const auto r = crop_ratio (current (), original);
        update (token, input,
                handle == crop_handle{}
                    ? move_crop (input, start, shift ? 0 : dx, ctrl ? 0 : dy)
                : shift ? scale_crop (input, start, handle, dx, dy, r)
                        : resize_crop (input, start, handle, dx, dy, r));
      }
    if (phase != drag_phase::update)
      finish (phase == drag_phase::cancel);
    return true;
  }

  void
  hover (std::optional<pointer_sample> at, const canvas_frame &frame)
  {
    const auto place = placed (frame);
    hovered = at && place ? hit (*place, *at) : std::nullopt;
    static constexpr const char *cursors[3][3]{
      { "nw-resize", "n-resize", "ne-resize" },
      { "w-resize", "move", "e-resize" },
      { "sw-resize", "s-resize", "se-resize" }
    };
    claim->set_cursor (hovered ? cursors[hovered->y + 1][hovered->x + 1]
                               : nullptr);
    claim->hint (
        !hovered ? ""
        : *hovered == crop_handle{}
            ? _ ("<b>move</b>: drag, <b>move vertically</b>: shift+drag, "
                 "<b>move horizontally</b>: ctrl+drag")
            : _ ("<b>resize</b>: drag, <b>keep aspect ratio</b>: shift+drag"));
    claim->redraw ();
  }

  void
  overlay (GtkSnapshot *snapshot, const canvas_frame &frame) const
  {
    const auto place = placed (frame);
    if (!place)
      return;
    const auto &b = frame.map.bounds;
    const auto corner = frame.map.forward ({ b.x - .5, b.y - .5 });
    const double width = b.width * frame.map.scale,
                 height = b.height * frame.map.scale;
    const auto rect = GRAPHENE_RECT_INIT (float (corner.x), float (corner.y),
                                          float (width), float (height));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &rect);
    const auto [x, y] = place->corner;
    const double w = place->width, h = place->height;

    cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle (cr, corner.x, corner.y, width, height);
    cairo_rectangle (cr, x, y, w, h);
    cairo_set_source_rgba (cr, .2, .2, .2, .8);
    cairo_fill (cr);

    const auto *preferences = context.preferences;
    const auto color
        = preferences ? current_guide_color (*preferences) : overlay_color{};
    const double bx = std::min (30., w / 3), by = std::min (30., h / 3);
    cairo_set_line_width (cr, 1);
    color.set (cr, true, .5);
    for (const double at : { x + bx, x + w - bx })
      {
        cairo_move_to (cr, at, y);
        cairo_line_to (cr, at, y + h);
      }
    for (const double at : { y + by, y + h - by })
      {
        cairo_move_to (cr, x, at);
        cairo_line_to (cr, x + w, at);
      }
    cairo_stroke (cr);
    if (preferences
        && (preferences->get (show_guides) || preferences->get (crop_guides)))
      draw_guides (cr, current_guides (*preferences), x, y, w, h, color);

    color.set (cr, true, 1);
    cairo_rectangle (cr, x, y, w, h);
    cairo_stroke (cr);
    if (const auto handle = active ? std::optional (active->handle) : hovered;
        handle && *handle != crop_handle{})
      {
        cairo_set_line_width (cr, 2);
        cairo_rectangle (cr, handle->x > 0 ? x + w - bx : x,
                         handle->y > 0 ? y + h - by : y, handle->x ? bx : w,
                         handle->y ? by : h);
        cairo_stroke (cr);
      }
    if (active)
      label (cr, place->area, x + w / 2, y + h / 2);
    cairo_destroy (cr);
  }

  void
  label (cairo_t *cr, pixel_rect area, double x, double y) const
  {
    const double r = double (area.width) / area.height;
    char text[64];
    if (r < 1)
      std::snprintf (text, sizeof text, "%d x %d (1 : %.2f)", area.width,
                     area.height, 1 / r);
    else
      std::snprintf (text, sizeof text, "%d x %d (%.2f : 1)", area.width,
                     area.height, r);
    auto *layout = gtk_widget_create_pango_layout (box, text);
    int width, height;
    pango_layout_get_pixel_size (layout, &width, &height);
    cairo_rectangle (cr, x - width / 2. - 6, y - height / 2. - 6, width + 12,
                     height + 12);
    cairo_set_source_rgba (cr, .2, .2, .2, .9);
    cairo_fill (cr);
    cairo_move_to (cr, x - width / 2., y - height / 2.);
    cairo_set_source_rgb (cr, .9, .9, .9);
    pango_cairo_show_layout (cr, layout);
    g_object_unref (layout);
  }

  void
  take (bool wanted, bool activate)
  {
    if (!attached || wanted == bool (claim))
      return;
    if (!wanted)
      {
        hovered.reset ();
        claim.reset ();
        return;
      }
    if (const auto *item = context.find (id);
        activate && item && !item->enabled)
      context.actions.send (context.editor.id (), set_enabled{ id, true });
    const auto weak = weak_from_this ();
    const auto call = [weak] (auto run)
      {
        return [weak, run] (auto &&...args)
          {
            using result
                = decltype (run (std::declval<controls &> (), args...));
            if (const auto s = weak.lock ())
              return run (*s, args...);
            return result ();
          };
      };
    claim = context.take_canvas (
        { .drag
          = call ([] (controls &s, drag_phase p, const pointer_sample &at,
                      const canvas_frame &f) { return s.drag (p, at, f); }),
          .hover
          = call ([] (controls &s, const std::optional<pointer_sample> &at,
                      const canvas_frame &f) { s.hover (at, f); }),
          .overlay
          = call ([] (controls &s, GtkSnapshot *snapshot,
                      const canvas_frame &f) { s.overlay (snapshot, f); }),
          .key
          = call ([] (controls &s, tool_key key)
                    { return key == tool_key::accept && (s.leave (), true); }),
          .view = call (
              [] (controls &s, render_options &options)
                { unframe (options, *s.context.editor.current (), s.id); }),
          .ended = call ([] (controls &s) { s.leave (); }) });
  }

  void
  leave ()
  {
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (tool), false);
  }

  void
  unbind ()
  {
    for (auto *margin : margins)
      if (margin)
        bauhaus::set_change (margin, {});
    finish (true);
    if (claim)
      claim.reset ();
    attached = false;
  }
};

// widgets can outlive the panel, so their callbacks go through its state
void
_connect (const std::shared_ptr<controls> &owner, GtkWidget *widget,
          const char *signal, auto run)
{
  gtk::on (widget, signal,
           [weak = std::weak_ptr (owner), run]
             {
               if (const auto s = weak.lock (); s && s->usable ())
                 run (*s);
             });
}

void
_aspect (const std::shared_ptr<controls> &s)
{
  std::vector<bauhaus::option> options{
    { freehand, _ ("freehand") }, { original_image, _ ("original image") }
  };
  for (const auto &[label, ratio] : ratios)
    {
      char value[16];
      std::snprintf (value, sizeof value, "  %4.2f",
                     double (ratio.width) / ratio.height);
      options.push_back (
          { int (options.size ()), std::string (_ (label)) + value });
    }
  options.push_back ({ custom, _ ("custom") });
  s->aspect = bauhaus::chooser (_ ("aspect"), options, _entry (s->current ()),
                                [weak = std::weak_ptr (s)] (int entry)
                                  {
                                    if (const auto s = weak.lock ())
                                      s->choose (entry);
                                  });
  gtk_widget_set_tooltip_text (
      s->aspect, _ ("set the aspect ratio\n"
                    "the list is sorted: from most square to least square"));
  gtk_widget_set_hexpand (s->aspect, true);
  s->turn = gtk_button_new_from_icon_name ("object-rotate-right-symbolic");
  gtk_widget_set_tooltip_text (
      s->turn, _ ("flip crop orientation between horizontal and vertical"));
  _connect (
      s, s->turn, "clicked", [] (controls &s)
        { s.send (turn_aspect (s.current (), s.input (), s.original)); });
  s->ratio = gtk_entry_new ();
  gtk_editable_set_width_chars (GTK_EDITABLE (s->ratio), 8);
  gtk_editable_set_max_width_chars (GTK_EDITABLE (s->ratio), 8);
  gtk_entry_set_placeholder_text (GTK_ENTRY (s->ratio), "x:y");
  gtk_widget_set_tooltip_text (s->ratio,
                               _ ("type ratio in x:y or decimal format"));
  _connect (s, s->ratio, "activate",
            [] (controls &s)
              {
                const auto wanted = parse_proportion (
                    gtk_editable_get_text (GTK_EDITABLE (s.ratio)));
                if (wanted)
                  s.send (choose_aspect (s.current (), crop_aspect::fixed,
                                         *wanted, s.input (), s.original));
                else
                  gtk_widget_add_css_class (s.ratio, "error");
              });

  auto *title = gtk_label_new (_ ("aspect"));
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  for (auto *widget : { s->aspect, s->ratio, s->turn })
    gtk_box_append (GTK_BOX (row), widget);
  gtk_box_append (GTK_BOX (s->box), title);
  gtk_box_append (GTK_BOX (s->box), row);
}

void
_tools (const std::shared_ptr<controls> &s)
{
  s->tool = gtk_toggle_button_new_with_label (_ ("edit crop"));
  gtk_widget_set_sensitive (s->tool, bool (s->context.take_canvas));
  gtk_widget_set_hexpand (s->tool, true);
  gtk_widget_set_tooltip_text (
      s->tool,
      _ ("resize: drag, keep center: shift+drag\n"
         "move vertically: shift+drag, move horizontally: ctrl+drag"));
  _connect (s, s->tool, "toggled",
            [] (controls &s)
              {
                s.take (
                    gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (s.tool)),
                    true);
              });
  auto *reset = gtk_button_new_with_label (_ ("reset area"));
  _connect (s, reset, "clicked",
            [] (controls &s)
              {
                auto crop = s.current ();
                const auto input = s.input ();
                crop.set_area (
                    input,
                    fit_crop (input, input, crop_ratio (crop, s.original)));
                s.send (crop);
              });
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_append (GTK_BOX (row), s->tool);
  gtk_box_append (GTK_BOX (row), reset);
  gtk_box_append (GTK_BOX (s->box), row);

  auto *margins = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  for (std::size_t i = 0; i < std::size (edges); ++i)
    {
      const auto &edge = edges[i];
      s->margins[i] = bauhaus::slider (
          _ (edge.label), { 0, 100, 0, 0, 2, 0, 100, "%" }, 0,
          [weak = std::weak_ptr (s), &edge] (drag_phase phase, double value)
            {
              if (const auto s = weak.lock ())
                s->slide (edge, phase, value);
            });
      gtk_widget_set_tooltip_text (s->margins[i], _ (edge.tooltip));
      gtk_box_append (GTK_BOX (margins), s->margins[i]);
    }
  auto *expander = gtk_expander_new (_ ("margins"));
  gtk_expander_set_child (GTK_EXPANDER (expander), margins);
  gtk_box_append (GTK_BOX (s->box), expander);

  if (s->context.preferences)
    gtk_box_append (
        GTK_BOX (s->box),
        module_guide_controls (*s->context.preferences, guide_module::crop,
                               s->context.redraw_canvas,
                               [weak = std::weak_ptr (s)]
                                 {
                                   const auto panel = weak.lock ();
                                   return panel && panel->usable ();
                                 }));
}

panel_content
_panel (const panel_context &context, instance_id id, bool quick)
{
  // proportions and margins in samples need the size of the photograph
  if (!context.original)
    return field_panel (context, id, quick);
  auto s = std::make_shared<controls> (context, id);
  _aspect (s);
  if (!quick)
    _tools (s);
  s->refresh ();
  panel_content panel{ s->box, [s] { s->unbind (); },
                       [s] (const instance &)
                         {
                           if (s->attached)
                             s->refresh ();
                         },
                       s->aspect };
  if (s->tool && context.take_canvas)
    panel.focus = [s] (bool on)
      {
        s->take (on, false);
        gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (s->tool), on);
      };
  return panel;
}
}

panel_content
crop_panel (const panel_context &context, instance_id id)
{
  return _panel (context, id, false);
}
panel_content
crop_quick (const panel_context &context, instance_id id)
{
  return _panel (context, id, true);
}
}
