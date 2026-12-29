/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorequal/panel.hpp"
#include "dt_hl_colorbalancergb_pick_cpu.h"
#include "dt_hl_colorequal_cursor_cpu.h"
#include "dt_hl_colorequal_gradient_cpu.h"
#include "runtime/analysis.h"
#include "runtime/frame_output.h"
#include "runtime/gamut.h"
#include "runtime/matrix.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <glib/gi18n.h>
#include <numbers>
#include <numeric>

namespace dt::ops
{
std::span<const panel_element>
colorequal_actions ()
{
  static constexpr std::array tabs{
    tab_element ("page/hue", N_ ("hue")),
    tab_element ("page/saturation", N_ ("saturation")),
    tab_element ("page/brightness", N_ ("brightness"))
  };
  return tabs;
}

namespace
{
using s = colorequal_settings;
constexpr auto group = "plugins/darkroom/colorequal";
const setting<int> graph_height{
  group, "graphheight", N_ ("height of the color equalizer graph"),
  200,   100,           300
};
const setting<int> page{ group, "gui_page", N_ ("page"), 0, 0, 2 };
const setting<bool> options{ group, "expand_options", N_ ("options") };
const setting<bool> controls{ group, "expand_control_sliders",
                              N_ ("control sliders") };

Halide::Runtime::Buffer<std::uint32_t, 2>
_gradient (int channel, float node, int width, int height)
{
  const auto &gamut
      = gamut_boundary (DT_COLORSPACE_LIN_REC709, saturation_formula::ucs);
  const auto m = columns (working_from_d65 (DT_COLORSPACE_LIN_REC709));
  Halide::Runtime::Buffer<std::uint32_t, 2> pixels (width, height);
  if (dt_hl_colorequal_gradient_cpu (gamut->raw_buffer (), m[0], m[1], m[2],
                                     m[3], m[4], m[5], m[6], m[7], m[8],
                                     channel, node, pixels))
    throw std::runtime_error ("cannot paint color equalizer gradient");
  return pixels;
}

std::vector<bauhaus::stop>
_stops (int c, float node)
{
  const auto ramp = _gradient (c, node, 64, 1);
  std::vector<bauhaus::stop> stops;
  for (int i = 0; i < 64; ++i)
    {
      const auto pixel = ramp (i, 0);
      stops.push_back (
          { i / 63.,
            { ((pixel >> 16) & 255) / 255.f, ((pixel >> 8) & 255) / 255.f,
              (pixel & 255) / 255.f, 1 } });
    }
  return stops;
}

struct plot
{
  double width, height;
  explicit plot (GtkWidget *widget)
      : width (std::max (1, gtk_widget_get_width (widget))),
        height (std::max (1, gtk_widget_get_height (widget) - 23))
  {
  }
  double
  degrees (double x) const
  {
    return 360 * x / width;
  }
  double
  y (double value, double limit) const
  {
    return 4 + height * (.5 - .5 * value / limit);
  }
  float
  value (double y, double limit) const
  {
    return std::clamp (1. - 2 * (y - 4) / height, -1., 1.) * limit;
  }
};

float
_degrees (colorequal_hsb sample)
{
  return std::fmod (sample.hue * 180 / std::numbers::pi_v<float> + 340.f,
                    360.f);
}

input_analysis
_hues (pixel_rect area)
{
  return [area] (device_chain &chain, const image_buffer &image,
                 const bound_operation &, const operation_context &context,
                 const memory_budget &, std::stop_token)
    { return typed_settings (colorequal_hues (chain, image, context, area)); };
}

struct panel_state
{
  panel_context context;
  instance_id id;
  GtkNotebook *book = nullptr;
  GtkWidget *graph = nullptr, *smoothing = nullptr, *picker = nullptr;
  GtkWidget *white = nullptr;
  GtkExpander *sliders = nullptr;
  GtkStack *stack = nullptr;
  std::array<GtkWidget *, 3> pages{};
  std::array<std::array<GtkWidget *, 8>, 3> widgets{};
  std::array<GtkWidget *, 4> guided{};
  std::array<GtkToggleButton *, 2> masks{};
  GtkCheckButton *use_filter = nullptr;
  gtk::connections links{};
  gtk::source opening{};
  std::optional<gesture> active{};
  std::optional<int> resizing{};
  int height = context.preferences ? context.preferences->get (graph_height)
                                   : graph_height.initial;
  int channel = 0, selected = 0, mask = 0;
  bool over = false, sync = false, ready = false;
  std::optional<colorequal_hsb> cursor{};
  std::optional<colorequal_pick> picked{};
  hue_picker request{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  std::shared_ptr<canvas_claim> claim{};
  s params{};
  std::optional<float> shift{};
  std::array<s::table, 3> curves{};
  bool focused = false;
  std::optional<request_id> accepted{};
  std::optional<pointer_sample> pointer{};
  std::optional<colorequal_preview> guide{};
  std::shared_ptr<const edit_session::snapshot> analyzing{};
  std::function<void ()> cancel{};
  std::shared_ptr<cairo_surface_t> background{};

  double
  limit () const
  {
    return channel ? 1 : 180;
  }
  void
  highlight ()
  {
    gtk_accessible_update_property (
        GTK_ACCESSIBLE (graph), GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, -limit (),
        GTK_ACCESSIBLE_PROPERTY_VALUE_MAX, limit (),
        GTK_ACCESSIBLE_PROPERTY_VALUE_NOW,
        double (params.curves[channel][selected]), -1);
    gtk_widget_queue_draw (graph);
  }

  void
  refresh (const s &p)
  {
    for (int c = 0; c < 3; ++c)
      if (shift != p.hue_shift || params.curves[c] != p.curves[c]
          || (!c && params.smoothing_hue != p.smoothing_hue))
        curves[c] = p.interpolate (c);
    params = p;
    gtk_widget_set_visible (smoothing, channel == 0);
    gtk_check_button_set_active (use_filter, p.use_filter);
    for (auto *w : guided)
      gtk_widget_set_visible (w, p.use_filter);
    gtk_stack_set_visible_child (stack, pages[channel]);
    if (shift != p.hue_shift)
      {
        shift = p.hue_shift;
        for (int c = 0; c < 3; ++c)
          for (int i = 0; i < 8; ++i)
            bauhaus::set_gradient (widgets[c][i],
                                   _stops (c, 45 * i + p.hue_shift));
      }
    highlight ();
  }

  void
  draw (const paint_context &ctx)
  {
    const plot g (graph);
    const auto w = int (g.width), h = int (g.height);
    if (!background || cairo_image_surface_get_width (background.get ()) != w
        || cairo_image_surface_get_height (background.get ()) != h)
      {
        background = { cairo_image_surface_create (CAIRO_FORMAT_RGB24, w, h),
                       cairo_surface_destroy };
        const auto pixels = _gradient (channel, 0, w, h);
        std::memcpy (cairo_image_surface_get_data (background.get ()),
                     pixels.data (), pixels.size_in_bytes ());
        cairo_surface_mark_dirty (background.get ());
      }
    auto *cr = ctx.cr;
    auto *axis = cairo_pattern_create_linear (0, 0, w, 0);
    for (const auto &stop : _stops (3, 0))
      cairo_pattern_add_color_stop_rgb (axis, stop.position, stop.color.red,
                                        stop.color.green, stop.color.blue);
    cairo_set_source (cr, axis);
    cairo_rectangle (cr, 0, h + 8, w, 11);
    cairo_fill (cr);
    cairo_pattern_destroy (axis);
    cairo_rectangle (cr, 0, 4, w, h);
    cairo_clip (cr);
    cairo_set_source_surface (cr, background.get (), 0, 4);
    cairo_paint (cr);
    cairo_set_source_rgba (cr, 0, 0, 0, .55);
    cairo_set_line_width (cr, .5);
    for (int i = 1; i < 8; ++i)
      {
        cairo_move_to (cr, g.width * i / 8, 4);
        cairo_line_to (cr, g.width * i / 8, h + 4);
        cairo_move_to (cr, 0, 4 + g.height * i / 8);
        cairo_line_to (cr, w, 4 + g.height * i / 8);
      }
    cairo_stroke (cr);
    cairo_set_source_rgba (cr, 1, 1, 1, .8);
    cairo_set_line_width (cr, 1.);
    cairo_move_to (cr, 0, g.y (0, 1));
    cairo_line_to (cr, w, g.y (0, 1));
    cairo_stroke (cr);
    cairo_set_line_width (cr, 2);
    constexpr double red = (180. + 20.) * 512 / 360;
    for (int i = int (red); i <= int (red) + 513; ++i)
      {
        const float sample = curves[channel][i % 512];
        const double x = (i - red) * w / 512;
        const double y
            = channel ? g.y (sample - 1, 1) : g.y (sample, std::numbers::pi);
        cairo_line_to (cr, x, y);
      }
    cairo_stroke (cr);
    for (int i = 0; i <= 8; ++i)
      {
        const int k = i % 8;
        const double x = (45 * i + params.hue_shift) * w / 360.;
        const double y = g.y (params.curves[channel][k], limit ());
        cairo_set_source_rgba (cr, 1, 1, 1, .5);
        cairo_set_line_width (cr, 6);
        cairo_move_to (cr, x, g.y (0, 1));
        cairo_line_to (cr, x, y);
        cairo_stroke (cr);
        cairo_set_line_width (cr, 3);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_arc (cr, x, y, 4, 0, 2 * std::numbers::pi);
        cairo_stroke_preserve (cr);
        if (k != selected || !over)
          cairo_set_source_rgb (cr, .31, .31, .31);
        cairo_fill (cr);
      }
    const auto line = [&] (float turn, double alpha)
      {
        cairo_set_source_rgba (cr, 1, 1, 1, alpha);
        cairo_set_line_width (cr, 1.5);
        cairo_move_to (cr, w * turn, 4);
        cairo_line_to (cr, w * turn, h + 4);
        cairo_stroke (cr);
      };
    if (cursor)
      line (_degrees (*cursor) / 360, 1);
    if (picked)
      {
        const auto [mean, lo, hi] = *picked;
        cairo_set_source_rgba (cr, 1, 1, 1, .3);
        if (hi < lo)
          {
            cairo_rectangle (cr, lo * w, 4, (1 - lo) * w, h);
            cairo_rectangle (cr, 0, 4, hi * w, h);
          }
        else
          cairo_rectangle (cr, lo * w, 4, (hi - lo) * w, h);
        cairo_fill (cr);
        line (mean, lo == hi ? .6 : .3);
      }
  }

  void
  select (int which)
  {
    sync = true;
    mask = which;
    for (int i = 0; i < 2; ++i)
      gtk_toggle_button_set_active (masks[i], which == i + 1);
    sync = false;
  }

  void
  clear_hover ()
  {
    cursor.reset ();
    if (claim)
      {
        claim->set_cursor (nullptr);
        claim->redraw ();
      }
    gtk_widget_queue_draw (graph);
  }

  void
  invalidate ()
  {
    analyzing.reset ();
    if (auto stop = std::exchange (cancel, {}))
      stop ();
    guide.reset ();
    ready = false;
    clear_hover ();
  }

  void
  analyze ()
  {
    const auto *item = context.find (id);
    if (!context.analyze || !item || !item->enabled || !claim
        || !claim->active ())
      return;
    analyzing = std::make_shared<const edit_session::snapshot> (
        context.editor.current ());
    cancel = context.analyze (
        id, measurement_grid::preview, colorequal_analyze,
        [this, weak = std::weak_ptr (analyzing)] (const typed_settings *value)
          {
            const auto ticket = weak.lock ();
            if (!ticket || *ticket != context.editor.current () || !value)
              return;
            guide = value->as<colorequal_preview> ();
            ready = true;
            if (pointer)
              claim->redraw ();
          });
  }

  bool
  matches (const canvas_frame &frame) const
  {
    return guide && (!accepted || frame.image->id == *accepted)
           && frame.image->request->closure.root == context.editor.current ();
  }

  void
  sample (const canvas_frame &frame)
  {
    const auto projection = frame.project (id);
    if (!projection)
      return;
    const auto shown = frame.map.reverse ({ pointer->x, pointer->y });
    const auto bounds = frame.map.bounds;
    if (shown.x < bounds.x - .5 || shown.x >= bounds.x + bounds.width - .5
        || shown.y < bounds.y - .5 || shown.y >= bounds.y + bounds.height - .5)
      return;
    const grid_map map (projection->bounds, 1,
                        frame.image->request->options.grid);
    cursor = guide->at (map.forward (projection->reverse (shown)));
    if (cursor)
      {
        claim->set_cursor ("none");
        gtk_widget_queue_draw (graph);
      }
  }

  void
  track (std::optional<pointer_sample> pos, const canvas_frame &frame)
  {
    pointer = pos;
    clear_hover ();
    if (pos && matches (frame))
      sample (frame);
  }

  bool
  wheel (GdkModifierType modifiers, double steps)
  {
    return scroll (modifiers, steps,
                   cursor ? std::optional (_degrees (*cursor)) : std::nullopt);
  }

  void
  overlay (GtkSnapshot *snapshot, const canvas_frame &frame)
  {
    if (!pointer || !matches (frame))
      return;
    if (!cursor)
      sample (frame);
    if (!cursor)
      return;
    const auto &image = *frame.image->frame;
    const auto &displayed
        = image.monitor_codes ? *image.monitor_codes : image.pixels;
    const auto x = pointer->x, y = pointer->y;
    const auto shown = frame.map.reverse ({ x, y });
    const pixel_rect pixel{ int (std::floor (shown.x + .5)),
                            int (std::floor (shown.y + .5)), 1, 1 };
    if (!contains (displayed.bounds (), pixel))
      return;
    const int radius
        = std::clamp (int (std::lround (16 / frame.map.scale)), 1, 48);
    const auto patch
        = displayed.crop (grown (pixel, radius, displayed.bounds ()));
    const auto &gamut
        = gamut_boundary (DT_COLORSPACE_LIN_REC709, saturation_formula::ucs);
    const auto m = columns (working_from_d65 (DT_COLORSPACE_LIN_REC709));
    const auto [h, sat, b] = *cursor;
    using table = Halide::Runtime::Buffer<float, 1>;
    table hue (curves[0].data (), 512), saturation (curves[1].data (), 512),
        brightness (curves[2].data (), 512), colors (7);
    if (dt_hl_colorequal_cursor_cpu (
            patch.raw (), image.monitor_codes.has_value (), h, sat, b, hue,
            saturation, brightness, gamut->raw_buffer (), m[0], m[1], m[2],
            m[3], m[4], m[5], m[6], m[7], m[8], colors))
      throw std::runtime_error ("cannot paint color equalizer cursor");
    const auto weights = params.weights (_degrees (*cursor));
    const double value
        = std::inner_product (weights.begin (), weights.end (),
                              params.curves[channel].begin (), 0.)
          / std::accumulate (weights.begin (), weights.end (), 0.);
    const auto label = channel ? std::format ("{:+.1f}%", 100 * value)
                               : std::format ("{:+.1f}°", value);
    graphene_rect_t bounds;
    graphene_rect_init (&bounds, x - 50, y - 38, 160, 76);
    auto *cr = gtk_snapshot_append_cairo (snapshot, &bounds);
    cairo_translate (cr, x, y);
    const auto pi = std::numbers::pi;
    const auto outline = [&]
      { cairo_set_source_rgb (cr, colors (6), colors (6), colors (6)); };
    outline ();
    cairo_set_line_width (cr, 8);
    const auto end = pi + pi / 2 * (value / limit ());
    if (value >= 0)
      cairo_arc (cr, 0, 0, 32, pi, end);
    else
      cairo_arc_negative (cr, 0, 0, 32, pi, end);
    cairo_stroke (cr);
    cairo_set_line_width (cr, 1.5);
    cairo_move_to (cr, -48, 0);
    cairo_line_to (cr, -16, 0);
    cairo_move_to (cr, 16, 0);
    cairo_line_to (cr, 24, 0);
    cairo_move_to (cr, 0, -36);
    cairo_line_to (cr, 0, -16);
    cairo_move_to (cr, 0, 16);
    cairo_line_to (cr, 0, 36);
    cairo_stroke (cr);
    for (int k : { 0, 3 })
      {
        cairo_set_source_rgba (cr, colors (k), colors (k + 1), colors (k + 2),
                               .9);
        cairo_arc (cr, 0, 0, k ? 8 : 16, 0, 2 * pi);
        cairo_fill_preserve (cr);
        outline ();
        cairo_set_line_width (cr, 1);
        cairo_stroke (cr);
      }
    g_autoptr (PangoLayout) layout
        = gtk_widget_create_pango_layout (graph, label.c_str ());
    int width, height;
    pango_layout_get_pixel_size (layout, &width, &height);
    cairo_set_source_rgba (cr, 0, 0, 0, .8);
    cairo_rectangle (cr, 24, -height / 2. - 4, width + 8, height + 8);
    cairo_fill (cr);
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_move_to (cr, 28, -height / 2.);
    pango_cairo_show_layout (cr, layout);
    cairo_destroy (cr);
  }

  void
  close ()
  {
    focused = false;
    pointer.reset ();
    invalidate ();
    claim.reset ();
    pending.reset ();
    opening = {};
    picked.reset ();
    if (context.cancel_pick)
      {
        context.cancel_pick (picker);
        context.cancel_pick (white);
      }
    select (0);
  }

  void
  take ()
  {
    if (!context.take_canvas || (claim && claim->active ()))
      return;
    canvas_tool tool{ .hover = [this] (auto pos, const canvas_frame &frame)
                        { track (pos, frame); },
                      .scroll =
                          [this] (pointer_sample pos, double, double dy,
                                  const canvas_frame &frame)
                        {
                          if (dy == 0)
                            return false;
                          track (pos, frame);
                          return wheel (pos.modifiers, -dy);
                        },
                      .overlay = [this] (GtkSnapshot *snapshot,
                                         const canvas_frame &frame)
                        { overlay (snapshot, frame); },
                      .ended =
                          [this]
                        {
                          pointer.reset ();
                          invalidate ();
                          select (0);
                        } };
    if (mask)
      tool.view = [this] (render_options &o)
        {
          const auto *entry = context.find (id);
          if (entry && entry->enabled)
            o.view = view_of<s> (id, colorequal_view{ channel, mask == 2 });
        };
    claim = context.take_canvas (std::move (tool));
    analyze ();
  }

  void
  resume ()
  {
    if (focused && context.canvas_free && context.canvas_free ())
      take ();
  }

  void
  display (int which)
  {
    if (mask && which)
      {
        select (which);
        claim->render ();
        return;
      }
    invalidate ();
    claim.reset ();
    select (which);
    if (focused || which)
      take ();
  }

  bool
  enable ()
  {
    const auto *item = context.find (id);
    return item
           && (item->enabled
               || context.actions.send (context.editor.id (),
                                        set_enabled{ id, true })
                      != action_result::rejected);
  }

  void
  toggle (int which)
  {
    if (sync)
      return;
    if (!gtk_toggle_button_get_active (masks[which - 1]))
      return display (0);
    if (!enable ())
      return close ();
    display (which);
  }

  void
  resize (int n, bool save)
  {
    height = std::clamp (n, graph_height.minimum, graph_height.maximum);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (graph), height);
    if (save && context.preferences)
      context.preferences->set (graph_height, height);
  }

  void
  point (pointer_sample p)
  {
    const plot g (graph);
    selected
        = (int (std::lround ((g.degrees (p.x) - params.hue_shift) / 45)) + 8)
          % 8;
    over = std::abs (g.y (params.curves[channel][selected], limit ()) - p.y)
           < 10;
    gtk_widget_set_cursor_from_name (graph, p.y >= height - 5 ? "ns-resize"
                                                              : nullptr);
    highlight ();
  }

  void
  change (s p)
  {
    if (context.find (id))
      context.actions.send (context.editor.id (),
                            replace_settings{ id, p, active });
  }

  void
  drag (drag_phase phase, pointer_sample sample)
  {
    if (phase == drag_phase::begin)
      {
        if (!context.find (id))
          return;
        gtk_widget_grab_focus (graph);
        if (sample.modifiers & GDK_CONTROL_MASK)
          {
            gtk_expander_set_expanded (sliders,
                                       !gtk_expander_get_expanded (sliders));
            return;
          }
        point (sample);
        if (sample.y >= height - 5)
          resizing = height;
        else if (over)
          active = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (resizing)
          resize (std::lround (sample.y) + 2, false);
        if (active)
          {
            auto p = params;
            p.curves[channel][selected]
                = plot (graph).value (sample.y, limit ());
            change (p);
          }
      }
    else
      {
        if (const auto size = std::exchange (resizing, {}))
          resize (phase == drag_phase::cancel ? *size : height,
                  phase == drag_phase::end);
        if (const auto end = std::exchange (active, {}))
          context.actions.send (context.editor.id (),
                                end_drag{ *end, phase == drag_phase::cancel });
      }
  }

  bool
  scroll (GdkModifierType mods, double steps, std::optional<float> degrees)
  {
    if (!context.find (id) || active)
      return false;
    if (mods == GDK_ALT_MASK)
      gtk_notebook_set_current_page (book,
                                     (channel + (steps > 0 ? 1 : 2)) % 3);
    else if (degrees)
      {
        auto p = params;
        p.adjust (channel, *degrees,
                  steps * (mods == GDK_CONTROL_MASK ? .1 : 1), ready);
        change (p);
      }
    else
      return false;
    return true;
  }

  void
  editor ()
  {
    gtk_expander_set_expanded (sliders, true);
    opening = gtk::idle (
        [this]
          {
            if (context.find (id))
              bauhaus::open_editor (widgets[channel][selected]);
          });
  }

  bool
  key (guint key, GdkModifierType mods)
  {
    if (active || !context.find (id))
      return false;
    if (key == GDK_KEY_Left || key == GDK_KEY_Right)
      {
        selected = (selected + (key == GDK_KEY_Right ? 1 : 7)) % 8;
        over = true;
        highlight ();
      }
    else if (key == GDK_KEY_Up || key == GDK_KEY_Down)
      {
        auto p = params;
        p.adjust (channel, 45 * selected + p.hue_shift,
                  (key == GDK_KEY_Up ? 1 : -1)
                      * (mods & GDK_CONTROL_MASK ? .1 : 1),
                  false);
        change (p);
      }
    else if (key == GDK_KEY_Return)
      editor ();
    else
      return false;
    return true;
  }

  void
  pick (GtkWidget *white_button = nullptr, bool area = false)
  {
    if (!white_button && context.cancel_pick
        && (gtk_widget_get_state_flags (picker) & GTK_STATE_FLAG_CHECKED))
      return context.cancel_pick (picker);
    if (!enable ())
      return;
    if (white_button)
      context.arm (
          { .button = white_button,
            .id = id,
            .space = measurement_space::working,
            .canceled = [this] { resume (); } },
          pending,
          [this] (const picked_colors &reading)
            {
              const auto &sample = reading.input;
              auto p = context.find<s> (id);
              if (!p)
                return;
              const auto m
                  = working_to_lms (context.editor.current ()->working);
              const auto &v = sample.maximum;
              Halide::Runtime::Buffer<float, 1> result (3);
              if (dt_hl_colorbalancergb_pick_cpu (m[0], m[1], m[2], m[3], m[4],
                                                  m[5], m[6], m[7], m[8], v[0],
                                                  v[1], v[2], result))
                return;
              p->white_level
                  = std::log2 (std::clamp (result (0), .25f, 65536.f));
              change (*p);
            });
    else
      {
        pending = std::make_shared<const edit_session::snapshot> (
            context.editor.current ());
        const auto weak = std::weak_ptr (pending);
        request (area,
                 [this, weak] (auto value)
                   {
                     auto ticket = weak.lock ();
                     if (!ticket || *ticket != context.editor.current ()
                         || !context.find (id))
                       return;
                     picked = value;
                     gtk_widget_queue_draw (graph);
                   });
      }
  }
};
}

void
colorequal_picker (GtkWidget *panel, hue_picker request)
{
  if (auto *state = gtk::attached<panel_state *> (panel))
    {
      (*state)->request = std::move (request);
      gtk_widget_set_sensitive ((*state)->picker, bool ((*state)->request));
    }
}

void
colorequal_reading (GtkWidget *panel, bool ready,
                    std::optional<colorequal_hsb> value)
{
  if (auto *state = gtk::attached<panel_state *> (panel))
    {
      auto *p = *state;
      p->ready = ready;
      p->cursor = value;
      gtk_widget_queue_draw (p->graph);
    }
}

bool
colorequal_scroll (GtkWidget *panel, GdkModifierType modifiers, double steps)
{
  auto *state = gtk::attached<panel_state *> (panel);
  return state && (*state)->wheel (modifiers, steps);
}

panel_content
colorequal_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto *box = GTK_BOX (panel.widget);
  auto state = std::make_shared<panel_state> (context, id);
  auto *p = state.get ();
  gtk::attach<panel_state *> (box, p);
  p->book = GTK_NOTEBOOK (gtk_notebook_new ());
  gtk_widget_add_css_class (GTK_WIDGET (p->book), "operation-tabs");
  gtk_notebook_set_show_border (p->book, false);
  gtk_box_append (box, GTK_WIDGET (p->book));
  p->stack = GTK_STACK (gtk_stack_new ());
  gtk_stack_set_vhomogeneous (p->stack, false);
  g_autoptr (PangoAttrList) tab_size = pango_attr_list_new ();
  pango_attr_list_insert (tab_size, pango_attr_scale_new (.92));
  const std::array names{ _ ("hue"), _ ("saturation"), _ ("brightness") };
  const std::array tips{ _ ("change hue hue-wise"),
                         _ ("change saturation hue-wise"),
                         _ ("change brightness hue-wise") };
  for (int c = 0; c < 3; ++c)
    {
      auto *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
      auto *tab = gtk_label_new (names[c]);
      gtk_label_set_attributes (GTK_LABEL (tab), tab_size);
      gtk_widget_set_tooltip_text (tab, tips[c]);
      gtk_notebook_append_page (p->book, body, tab);
      g_object_set (gtk_notebook_get_page (p->book, body), "tab-expand", TRUE,
                    "tab-fill", TRUE, nullptr);
      p->pages[c] = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
      gtk_stack_add_child (p->stack, p->pages[c]);
    }

  panel.primary = p->graph = drawing_area (
      _ ("color equalizer"), 130, p->height, [state] (const paint_context &ctx)
        { state->draw (ctx); }, GTK_ACCESSIBLE_ROLE_SLIDER);
  gtk_widget_set_tooltip_text (
      p->graph, _ ("double-click to reset the curve\nmiddle-click to toggle "
                   "the control sliders\nalt+scroll to change page"));
  gtk_widget_set_focusable (p->graph, true);
  gtk_box_append (box, p->graph);
  gtk::attach<field_address> (p->book, id, "page");
  gtk::attach<field_address> (p->graph, id, "graph");

  const auto move = [&] (GtkBox *target, const char *key)
    {
      auto *w = field_control (panel, key);
      auto keep = gtk::hold (w);
      gtk_box_remove (box, w);
      gtk_box_append (target, w);
      return w;
    };
  auto *placement = move (box, "hue_shift");
  p->picker = bauhaus::add_picker (placement,
                                   _ ("pick hue from image and visualize "
                                      "it\nctrl+click to select an area"));
  if (context.pick_input)
    p->request
        = [p, weak = std::weak_ptr (state)] (bool area, hue_receiver receive)
      {
        p->context.pick_input (
            p->picker, p->id,
            area ? sample_extent::area : sample_extent::point, _hues,
            [weak, receive] (const typed_settings *value)
              {
                receive (value ? value->as<std::optional<colorequal_pick>> ()
                               : std::nullopt);
                if (!value)
                  if (auto panel = weak.lock ())
                    panel->resume ();
              });
      };
  gtk_widget_set_sensitive (p->picker, bool (p->request));
  bind_input (p->picker, { .secondary =
                               [p] (pointer_sample)
                             {
                               if (p->request)
                                 p->pick (nullptr, true);
                             },
                           .capture = true });
  p->links.push_back (gtk::connect (
      p->picker, "clicked",
      [p]
        {
          if (!p->request)
            return;
          auto *seat = gdk_display_get_default_seat (
              gtk_widget_get_display (p->picker));
          auto *keyboard = seat ? gdk_seat_get_keyboard (seat) : nullptr;
          p->pick (nullptr, keyboard
                                && (gdk_device_get_modifier_state (keyboard)
                                    & GDK_CONTROL_MASK));
        }));

  const auto section = [&] (const setting<bool> &key, GtkWidget *body)
    {
      auto *expander = GTK_EXPANDER (gtk_expander_new (_ (key.label)));
      gtk_expander_set_child (expander, body);
      gtk_box_append (box, GTK_WIDGET (expander));
      if (auto *preferences = context.preferences)
        {
          gtk_expander_set_expanded (expander, preferences->get (key));
          p->links.push_back (gtk::connect (
              expander, "notify::expanded",
              [preferences, expander, &key]
                {
                  preferences->set (
                      key, bool (gtk_expander_get_expanded (expander)));
                }));
        }
      return expander;
    };
  auto *settings = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  section (options, GTK_WIDGET (settings));
  auto *white = p->white = bauhaus::add_picker (
      move (settings, "white_level"), _ ("pick white level from image"));
  gtk_widget_set_sensitive (white, bool (context.pick_area));
  if (context.pick_area)
    p->links.push_back (
        gtk::connect (white, "clicked", [p, white] { p->pick (white); }));
  p->smoothing = move (settings, "smoothing_hue");
  const auto &flag = slider_spec (s::name, "use_filter");
  auto *filter = gtk_check_button_new_with_label (_ (flag.label));
  gtk_widget_set_tooltip_text (filter, _ (flag.tooltip));
  gtk::attach<field_address> (filter, id, flag.key);
  gtk_box_append (settings, filter);
  p->use_filter = GTK_CHECK_BUTTON (filter);
  p->links.push_back (gtk::connect (
      filter, "toggled",
      [p] (GtkCheckButton *button)
        {
          auto value = p->context.find<s> (p->id);
          const bool active = gtk_check_button_get_active (button);
          if (value && active != value->use_filter)
            {
              value->use_filter = active;
              p->change (*value);
            }
        }));
  p->guided = { move (settings, "chroma_size"), move (settings, "threshold"),
                move (settings, "contrast"), move (settings, "param_size") };
  const auto mask = [&] (int i, const char *tip)
    {
      auto *button = toggle_button (
          tip,
          [] (const paint_context &ctx)
            {
              cairo_rectangle (ctx.cr, 0, 0, 16, 16);
              cairo_arc (ctx.cr, 8, 8, 6, 0, 2 * std::numbers::pi);
              cairo_set_fill_rule (ctx.cr, CAIRO_FILL_RULE_EVEN_ODD);
              cairo_fill (ctx.cr);
            });
      auto *slider = p->guided[i ? 1 : 3];
      gtk_widget_add_css_class (button, "flat");
      gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
      auto *body = gtk_widget_get_first_child (slider);
      gtk_widget_set_size_request (button, gtk_widget_get_margin_end (body),
                                   -1);
      gtk_widget_set_margin_end (body, 0);
      gtk_box_append (GTK_BOX (slider), button);
      p->masks[i] = GTK_TOGGLE_BUTTON (button);
      gtk_widget_set_sensitive (button, bool (context.take_canvas));
      if (context.take_canvas)
        p->links.push_back (
            gtk::connect (button, "toggled", [p, i] { p->toggle (i + 1); }));
    };
  mask (0, _ ("visualize changed output for the selected tab.\nred shows "
              "increased values, blue decreased"));
  mask (1, _ ("visualize weighting function on changed output and view "
              "weighting curve.\nred shows possibly changed data, blueish "
              "parts will not be changed"));
  p->sliders = section (controls, GTK_WIDGET (p->stack));
  for (int c = 0; c < 3; ++c)
    for (int i = 0; i < 8; ++i)
      p->widgets[c][i] = move (GTK_BOX (p->pages[c]), s::keys[c][i]);
  p->channel = context.preferences ? context.preferences->get (page) : 0;
  gtk_notebook_set_current_page (p->book, p->channel);
  p->links.push_back (
      gtk::connect (p->book, "switch-page",
                    [p] (GtkNotebook *, GtkWidget *, guint index)
                      {
                        if (!p->context.find (p->id))
                          return;
                        p->channel = index;
                        p->background.reset ();
                        p->refresh (p->params);
                        if (p->mask)
                          p->claim->render ();
                        else if (p->claim)
                          p->claim->redraw ();
                        if (auto *prefs = p->context.preferences)
                          prefs->set (page, p->channel);
                      }));

  bind_input (p->graph,
              { .drag = [p] (drag_phase phase, pointer_sample sample)
                  { p->drag (phase, sample); },
                .motion = [p] (pointer_sample sample) { p->point (sample); },
                .leave =
                    [p]
                  {
                    p->over = false;
                    p->highlight ();
                  },
                .secondary =
                    [p] (pointer_sample sample)
                  {
                    p->point (sample);
                    p->editor ();
                  },
                .scroll =
                    [p] (pointer_sample sample, double, double dy)
                  {
                    if (sample.modifiers == (GDK_SHIFT_MASK | GDK_ALT_MASK))
                      {
                        p->resize (p->height + int (dy), true);
                        return true;
                      }
                    return p->scroll (sample.modifiers, -dy,
                                      plot (p->graph).degrees (sample.x));
                  },
                .key = [p] (guint key, GdkModifierType mods)
                  { return p->key (key, mods); },
                .double_click =
                    [p] (pointer_sample sample)
                  {
                    p->point (sample);
                    auto value = p->params;
                    auto &nodes = value.curves[p->channel];
                    if (p->over)
                      nodes[p->selected] = 0;
                    else
                      nodes.fill (0);
                    p->change (value);
                  },
                .middle =
                    [p] (pointer_sample)
                  {
                    gtk_expander_set_expanded (
                        p->sliders, !gtk_expander_get_expanded (p->sliders));
                  },
                .discrete = true });
  p->links.push_back (
      gtk::connect (panel.widget, "unmap", [p] { p->close (); }));
  panel.focus = [state] (bool on)
    {
      state->focused = on;
      if (on)
        state->take ();
      else
        state->close ();
    };
  panel.preview = [state] (const view_frame *frame)
    {
      state->invalidate ();
      state->accepted.reset ();
      state->picked.reset ();
      if (frame)
        {
          state->accepted = frame->id;
          state->analyze ();
        }
    };
  p->refresh (present (context.find<s> (id)));
  panel.refresh
      = [state, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      state->pending.reset ();
      state->picked.reset ();
      const auto value = item.params.as<s> ();
      state->invalidate ();
      if ((!item.enabled || !value.use_filter) && state->mask)
        state->display (0);
      state->refresh (value);
    };
  panel.unbind = [state, box, unbind = std::move (panel.unbind)]
    {
      gtk::detach<panel_state *> (box);
      state->links.clear ();
      state->request = {};
      state->close ();
      unbind_input (state->picker);
      unbind_input (state->graph);
      unbind ();
    };
  bind_tabs (panel, context, id, p->book,
             { .elements = colorequal_actions () });
  return panel;
}
}
