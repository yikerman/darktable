/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/panel.hpp"
#include "ops/crop/tool.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/guides.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
namespace
{
struct named_ratio
{
  std::string label;
  proportion ratio;
};

constexpr auto group = "plugins/darkroom/crop";
constexpr int limit = 1'000'000'000;
const setting<int> ratio_d{ group, "ratio_d", N_ ("aspect width"),
                            -1,    -1,        limit };
const setting<int> ratio_n{ group, "ratio_n", N_ ("aspect height"),
                            -1,    -1,        limit };
const setting<bool> expand_margins{ group, "expand_margins", N_ ("margins") };

proportion
_landscape (proportion ratio)
{
  return ratio.width < ratio.height ? ratio.turned () : ratio;
}

std::optional<proportion>
_extra (std::string_view text)
{
  const auto number = [] (std::string_view value) -> int
    {
      while (!value.empty () && g_ascii_isspace (value.front ()))
        value.remove_prefix (1);
      while (!value.empty () && g_ascii_isspace (value.back ()))
        value.remove_suffix (1);
      int n;
      const auto end = value.data () + value.size ();
      const auto [after, ec] = std::from_chars (value.data (), end, n);
      return ec == std::errc{} && after == end && n > 0 && n <= limit ? n : 0;
    };
  const auto at = text.find_first_of (":/");
  if (at == text.npos)
    return {};
  const proportion p{ number (text.substr (0, at)),
                      number (text.substr (at + 1)) };
  if (!p.width || !p.height)
    return {};
  return _landscape (p);
}

std::vector<named_ratio>
_ratios (const panel_context &context)
{
  std::vector<named_ratio> list{ { _ ("square"), { 1, 1 } },
                                 { _ ("10:8 in print"), { 2445, 2032 } },
                                 { _ ("5:4, 4x5, 8x10"), { 5, 4 } },
                                 { _ ("11x14"), { 14, 11 } },
                                 { _ ("45x35, portrait"), { 45, 35 } },
                                 { _ ("8.5x11, letter"), { 110, 85 } },
                                 { _ ("4:3, VGA, TV"), { 4, 3 } },
                                 { _ ("5x7"), { 7, 5 } },
                                 { _ ("ISO 216, DIN 476, A4"),
                                   { 14142136, 10000000 } },
                                 { _ ("3:2, 4x6, 35mm"), { 3, 2 } },
                                 { _ ("16:10, 8x5"), { 16, 10 } },
                                 { _ ("golden cut"), { 16180340, 10000000 } },
                                 { _ ("16:9, HDTV"), { 16, 9 } },
                                 { _ ("widescreen"), { 185, 100 } },
                                 { _ ("1.91:1"), { 1080, 566 } },
                                 { _ ("2:1, Univisium"), { 2, 1 } },
                                 { _ ("CinemaScope"), { 235, 100 } },
                                 { _ ("21:9"), { 237, 100 } },
                                 { _ ("anamorphic"), { 239, 100 } },
                                 { _ ("65:24, XPan"), { 65, 24 } },
                                 { _ ("3:1, panorama"), { 300, 100 } } };

  if (!context.preferences)
    return list;
  const auto extras = context.preferences->entries (
      "plugins/darkroom/clipping/extra_aspect_ratios");
  if (extras.empty ())
    return list;
  for (const auto &[name, text] : extras)
    if (auto value = _extra (text))
      list.push_back ({ name, *value });
    else if (context.report)
      context.report (
          std::string (_ ("invalid crop ratio, expected number:number"))
          + " - " + name);

  // equal named pairs keep the first label, including a built-in one
  std::ranges::stable_sort (
      list,
      [] (proportion a, proportion b)
        {
          const auto x = std::int64_t (a.width) * b.height;
          const auto y = std::int64_t (b.width) * a.height;
          return x != y ? x < y : a.width < b.width;
        },
      &named_ratio::ratio);
  list.erase (std::ranges::unique (list, {}, &named_ratio::ratio).begin (),
              list.end ());
  return list;
}

std::string
_caption (std::string_view name, proportion ratio)
{
  return std::format ("{}  {:.2f}", name, double (ratio.width) / ratio.height);
}

void
_remember (settings_store &prefs, crop_aspect aspect, proportion ratio)
{
  const bool fixed = aspect == crop_aspect::fixed;
  prefs.set (ratio_d, fixed ? ratio.width : int (aspect != crop_aspect::free));
  prefs.set (ratio_n, fixed ? ratio.height : 0);
}

crop_settings
_choose (crop_settings prior, crop_aspect aspect, proportion ratio,
         pixel_rect input, pixel_rect original)
{
  auto crop = choose_aspect (prior, aspect, ratio, input, original);
  // named ratios can have equal slopes but distinct integer pairs
  if (aspect == crop_aspect::fixed)
    crop.ratio
        = crop.ratio.width < crop.ratio.height ? ratio.turned () : ratio;
  return crop;
}

// entries of the menu. the edit stores the proportion itself
constexpr int freehand = 0, original_image = 1, first_ratio = 2;
constexpr int custom = -1;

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
  GtkWidget *aspect = nullptr, *turn = nullptr;
  std::vector<proportion> ratios;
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
  gtk::source fade;
  double hint_opacity = 0;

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

  bool
  send (const crop_settings &crop, std::optional<gesture> token = {})
  {
    const auto result = context.actions.send (
        context.editor.id (), replace_settings{ id, crop, token });
    if (result == action_result::rejected && usable ())
      refresh ();
    return result == action_result::changed
           || result == action_result::unchanged;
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
    gtk_widget_set_sensitive (turn, crop.aspect != crop_aspect::free);
    if (crop.aspect == crop_aspect::fixed)
      {
        const auto r = _landscape (crop.ratio);
        auto found = std::ranges::find (ratios, r);
        if (found == ratios.end ())
          found = std::ranges::find (ratios, reduced (r), reduced);
        if (found == ratios.end ())
          bauhaus::set_custom_choice (
              aspect,
              { custom,
                _caption (std::format ("{}:{}", r.width, r.height), r) });
        else
          bauhaus::set_choice (aspect,
                               first_ratio + int (found - ratios.begin ()));
      }
    else
      bauhaus::set_choice (aspect, crop.aspect == crop_aspect::free
                                       ? freehand
                                       : original_image);
    gtk_widget_remove_css_class (aspect, "error");
    const double values[]{ crop.left, 1. - crop.right, crop.top,
                           1. - crop.bottom };
    for (std::size_t i = 0; i < margins.size (); ++i)
      if (margins[i])
        bauhaus::set_value (margins[i], 100 * values[i]);
    if (claim)
      claim->redraw ();
  }

  void
  choose (crop_aspect kind, proportion value = {})
  {
    if (send (_choose (current (), kind, value, input (), original))
        && context.preferences)
      _remember (*context.preferences, kind, value);
  }

  void
  choose (int entry)
  {
    if (entry == freehand)
      choose (crop_aspect::free);
    else if (entry == original_image)
      choose (crop_aspect::original);
    else
      choose (crop_aspect::fixed, ratios[entry - first_ratio]);
  }

  void
  type (std::string_view text)
  {
    if (const auto wanted = parse_proportion (text))
      choose (crop_aspect::fixed, _landscape (*wanted));
    else
      {
        gtk_widget_add_css_class (aspect, "error");
        if (context.report)
          context.report (_ ("invalid ratio format, expected a positive "
                             "number or number:number"));
      }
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
    // the preview may resize after the crop, before the canvas transform
    const auto edge = [&] (int x, int y)
      {
        return frame.map.forward (
            view->forward (point_in<space::input>{ x - .5, y - .5 }));
      };
    const auto first = edge (area.x, area.y);
    const auto last = edge (area.x + area.width, area.y + area.height);
    return placement{ *view, view->bounds,     area,
                      first, last.x - first.x, last.y - first.y };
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
    const bool cancel = phase == drag_phase::cancel
                        || !same_control_input (frame, context.editor, id);
    if (phase == drag_phase::begin)
      {
        if (cancel || !place)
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
    if (place && !cancel)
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
    if (cancel || phase == drag_phase::end)
      finish (cancel);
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
    if (hint_opacity > 0)
      {
        cairo_set_line_width (cr, 2);
        color.set (cr, true, hint_opacity);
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
      }
    cairo_set_line_width (cr, 1);
    if (preferences && guides_visible (*preferences, crop_settings::name))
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
  take (bool wanted)
  {
    if (!attached || wanted == bool (claim))
      return;
    if (!wanted)
      {
        fade = {};
        hovered.reset ();
        claim.reset ();
        return;
      }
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
          .key = call (
              [] (controls &s, tool_key key)
                { return key == tool_key::accept && (s.take (false), true); }),
          .view = call (
              [] (controls &s, render_options &options)
                {
                  if (const auto *item = s.context.find (s.id))
                    {
                      const auto draft
                          = checked (s.context.editor.with_instance (s.id));
                      unframe (options, *draft, s.id);
                      if (!item->enabled)
                        options.unframed.erase (s.id);
                    }
                }),
          .ended = call ([] (controls &s) { s.take (false); }) });
    hint_opacity = 1;
    fade = gtk::every (32, call (
                               [start = g_get_monotonic_time ()] (controls &s)
                                 {
                                   const auto elapsed
                                       = g_get_monotonic_time () - start;
                                   s.hint_opacity
                                       = 1 - elapsed / (2. * G_USEC_PER_SEC);
                                   s.claim->redraw ();
                                   return s.hint_opacity > 0;
                                 }));
  }

  void
  unbind ()
  {
    for (auto *margin : margins)
      if (margin)
        bauhaus::set_change (margin, {});
    finish (true);
    take (false);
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
  for (const auto &[name, ratio] : _ratios (s->context))
    {
      options.push_back ({ int (options.size ()), _caption (name, ratio) });
      s->ratios.push_back (ratio);
    }
  const auto weak = std::weak_ptr (s);
  s->aspect = bauhaus::chooser (
      _ ("aspect"), options, freehand,
      [weak] (int entry)
        {
          if (const auto s = weak.lock (); s && s->usable ())
            s->choose (entry);
        },
      freehand,
      [weak] (std::string_view text)
        {
          if (const auto s = weak.lock (); s && s->usable ())
            s->type (text);
        });
  gtk_widget_set_tooltip_text (
      s->aspect, _ ("set the aspect ratio\n"
                    "the list is sorted: from most square to least square\n"
                    "to enter custom aspect ratio open the combobox and type "
                    "ratio in x:y or decimal format"));
  gtk_widget_set_hexpand (s->aspect, true);
  s->turn = icon_button (
      _ ("flip crop orientation between horizontal and vertical"),
      [] (const paint_context &ctx)
        {
          auto *cr = ctx.cr;
          const double size = std::min (ctx.width, ctx.height) - 2;
          cairo_translate (cr, (ctx.width - size) / 2,
                           (ctx.height - size) / 2);
          cairo_scale (cr, size, size);
          cairo_set_line_width (cr, 1.2 / size);
          cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
          cairo_move_to (cr, .65, 0);
          cairo_line_to (cr, .5, .05);
          cairo_line_to (cr, .6, .25);
          cairo_new_sub_path (cr);
          cairo_arc (cr, .5, .5, .45, -4 * std::numbers::pi / 9,
                     11 * std::numbers::pi / 9);
          cairo_stroke (cr);
        });
  gtk_widget_add_css_class (s->turn, "flat");
  _connect (
      s, s->turn, "clicked", [] (controls &s)
        { s.send (turn_aspect (s.current (), s.input (), s.original)); });

  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_box_append (row, s->aspect);
  gtk_box_append (row, s->turn);
  gtk_box_append (GTK_BOX (s->box), GTK_WIDGET (row));
}

void
_margins (const std::shared_ptr<controls> &s)
{
  auto *margins = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  for (std::size_t i = 0; i < std::size (edges); ++i)
    {
      const auto &edge = edges[i];
      s->margins[i] = bauhaus::slider (
          _ (edge.label), { 0, 100, 0, 0, 4, 0, 100, "%" }, 0,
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
  if (s->context.preferences)
    {
      gtk_expander_set_expanded (GTK_EXPANDER (expander),
                                 s->context.preferences->get (expand_margins));
      _connect (s, expander, "notify::expanded",
                [expander] (controls &s)
                  {
                    s.context.preferences->set (
                        expand_margins, bool (gtk_expander_get_expanded (
                                            GTK_EXPANDER (expander))));
                  });
    }
  gtk_box_append (GTK_BOX (s->box), expander);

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
    _margins (s);
  s->refresh ();
  panel_content panel{ s->box, [s] { s->unbind (); },
                       [s] (const instance &)
                         {
                           if (s->attached)
                             s->refresh ();
                         },
                       s->aspect };
  panel.draws_guides = !quick;
  if (!quick && context.take_canvas)
    panel.focus = [s] (bool on) { s->take (on); };
  if (context.preferences)
    panel.reset
        = [s] { _remember (*s->context.preferences, crop_aspect::free, {}); };
  return panel;
}
}

crop_settings
crop_defaults (const panel_context &context)
{
  const auto &prefs = *context.preferences;
  const auto width = prefs.get (ratio_d), height = prefs.get (ratio_n);
  if (width <= 0 || height < 0 || (height == 0 && width != 1))
    return {};
  // a later frame can be portrait even when the crop input is landscape
  const auto id = context.editor.next_instance ();
  if (!id)
    return {};
  const auto draft = insert_default (*context.editor.current (),
                                     { *id, crop_settings{}, false });
  if (!draft)
    return {};
  const auto original = photo_frame (*context.original).bounds;
  const auto input
      = controls_before (**draft, *id, original_frame (*context.original))
            .input.bounds;
  if (height == 0)
    return _choose ({}, crop_aspect::original, {}, input, original);
  return _choose ({}, crop_aspect::fixed, _landscape ({ width, height }),
                  input, original);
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
