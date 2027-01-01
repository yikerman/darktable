/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/scopes.hpp"
#include "codecs/input.h"
#include "core/curve.h"
#include "dt_hl_hdr_to_hdr_cpu.h"
#include "dt_hl_scope_average_cpu.h"
#include "dt_hl_scope_coordinates_cpu.h"
#include "dt_hl_scope_ring_cpu.h"
#include "dt_hl_scope_wave_cpu.h"
#include "dt_hl_vectorscope_cpu.h"
#include "ops/colorharmonizer/panel.hpp"
#include "runtime/device.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/settings.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/inspection.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <ranges>
#include <sstream>

namespace dt
{
std::vector<scope_mark>
scope_grid (const dt_color_target_t &target)
{
  const auto transfer = dt_colorspaces_hdr_transfer (target.type);
  if (!transfer)
    return {};
  const bool pq = transfer == DT_HDR_PQ;
  const std::array values{
    1.f, 10.f, 100.f, DT_HDR_REFERENCE_WHITE_NITS, 1000.f, 4000.f, target.peak
  };
  constexpr auto size = int (values.size ());
  auto input = image_buffer::allocate (
      { 0, 0, size, 1 }, { color_model::rgb, channel_role::padding });
  for (int i = 0; i < size; ++i)
    for (int c = 0; c < 4; ++c)
      input (i, 0, c) = values[i] / DT_HDR_REFERENCE_WHITE_NITS;
  auto signal = image_buffer::allocate (input.bounds (), input.format ());
  if (dt_hl_hdr_to_hdr_cpu (input.raw (), 1, 0, 0, 0, 1, 0, 0, 0, 1,
                            DT_HDR_NONE, transfer, signal.raw ()))
    throw std::runtime_error (_ ("cannot compute the HDR scale"));
  const double peak = signal (size - 1, 0, 0);
  std::vector<scope_mark> marks;
  for (int i = 0; i < (pq ? size - 1 : 3); ++i)
    {
      const double pos = pq ? signal (i, 0, 0) : .25 * (i + 1);
      if (std::abs (pos - peak) < .03)
        continue;
      const bool white
          = pq ? values[i] == DT_HDR_REFERENCE_WHITE_NITS : i == 2;
      auto label = pq ? std::format ("{:.0f}", values[i])
                      : std::format ("{:.0f}%", 100 * pos);
      if (pq && white)
        label += _ (" nits");
      marks.push_back ({ pos, std::move (label), white, false });
    }
  if (peak <= .999)
    marks.push_back ({ peak,
                       std::format ("{} {:.0f}", _ ("peak"), target.peak),
                       false, true });
  return marks;
}

namespace
{
using namespace ops;
using Halide::Runtime::Buffer;
enum class mode : unsigned
{
  off,
  picker,
  histogram,
  waveform,
  parade,
  vectorscope,
  split
};
enum class scope_space
{
  luv,
  azbz,
  ryb
};
constexpr double turn = 2 * std::numbers::pi;
constexpr int ring_steps = 288, diameter = 384;
constexpr const char *group = "plugins/darkroom/histogram";
constexpr const char *wheel = "plugins/darkroom/histogram/vectorscope";
constexpr std::array spaces{ "u*v*", "AzBz", "RYB" };
constexpr std::array channel_names{ N_ ("red"), N_ ("green"), N_ ("blue") };
constexpr std::array channel_keys{ "show_red", "show_green", "show_blue" };

struct vertex
{
  double x, y;
  std::array<float, 3> color;
};

struct graph
{
  struct marker
  {
    double x, y;
    scope_point::role kind;
  };
  std::string profile;
  std::vector<scope_mark> marks;
  scope_counts histogram{};
  Buffer<uint8_t, 3> wave;
  Buffer<uint8_t, 2> density;
  std::array<vertex, ring_steps> ring{};
  std::vector<marker> markers;
  double radius = 0;
};

static double
_scale (double relative, bool linear)
{
  return linear ? relative : std::log1p (29 * relative) / std::log (30.);
}

static Buffer<float, 3>
_coordinates (const scope_image &source, scope_space type)
{
  static const auto lut = []
    {
      std::array<float, 6145> table{};
      sample_curve ({ { 0, 0 },
                      { 1. / 6, 1. / 3 },
                      { 2. / 6, .472217 },
                      { .5, .611105 },
                      { 4. / 6, .715271 },
                      { 5. / 6, 5. / 6 },
                      { 1, 1 } },
                    interpolation::cubic_spline, table);
      return table;
    }();
  Buffer<const float, 1> spline (lut.data (), int (lut.size ()));
  const auto linear = type == scope_space::ryb
                          ? scope_primaries (source)
                          : scope_linear (source, DT_COLORSPACE_LIN_REC2020);
  const auto &m = working_profile (DT_COLORSPACE_LIN_REC2020).to_xyz;
  const auto size = linear.bounds ();
  Buffer<float, 3> xy (size.width, size.height, 2);
  if (dt_hl_scope_coordinates_cpu (linear.raw (), spline.raw_buffer (),
                                   int (type), m[0], m[1], m[2], m[3], m[4],
                                   m[5], m[6], m[7], m[8], xy.raw_buffer ()))
    throw std::runtime_error (_ ("cannot project scope colors"));
  return xy;
}

static void
_ring (graph &result, const bound_target &target, scope_space type,
       bool linear)
{
  auto codes = image_buffer::allocate (
      { 0, 0, ring_steps, 1 }, { color_model::rgb, channel_role::padding });
  if (dt_hl_scope_ring_cpu (codes.raw ()))
    throw std::runtime_error (_ ("cannot build the hue ring"));
  const auto xy = _coordinates ({ codes, target }, type);
  const auto rgb = scope_linear ({ codes, target }, DT_COLORSPACE_LIN_REC709);
  static const curve_points inverse{
    { 0, 0 },        { 1. / 6, .083333 }, { 2. / 6, .166667 },
    { .5, .383838 }, { 4. / 6, .586575 }, { 5. / 6, .833333 },
    { 1, 1 }
  };
  for (int i = 0; i < ring_steps; ++i)
    {
      auto &node = result.ring[i];
      if (type == scope_space::ryb)
        {
          const double hue = double (i) / ring_steps;
          node.x = .01 * std::cos (turn * hue);
          node.y = .01 * std::sin (turn * hue);
          const double pos = spline (inverse, interpolation::cubic_spline, hue)
                             * ring_steps;
          const int low = int (pos);
          for (int c = 0; c < 3; ++c)
            node.color[c] = std::lerp (codes (low, 0, c),
                                       codes ((low + 1) % ring_steps, 0, c),
                                       float (pos - low));
        }
      else
        {
          node.x = xy (i, 0, 0);
          node.y = xy (i, 0, 1);
          const float high
              = std::max ({ rgb (i, 0, 0), rgb (i, 0, 1), rgb (i, 0, 2) });
          for (int c = 0; c < 3; ++c)
            node.color[c] = std::clamp (rgb (i, 0, c) / high, 0.f, 1.f);
        }
      result.radius = std::max (result.radius, std::hypot (node.x, node.y));
    }
  for (auto &node : result.ring)
    {
      const double length = std::hypot (node.x, node.y);
      if (length)
        {
          const double scale
              = _scale (length / result.radius, linear) / length;
          node.x *= scale;
          node.y *= scale;
        }
    }
}

static graph
_measure (const scope_image &source, mode selected, bool vertical,
          scope_space type, bool linear, std::span<const scope_point> samples,
          const std::optional<sample_box> &selection, std::stop_token stop)
{
  check_canceled (stop);
  graph result;
  const auto &profile = source.target;
  result.marks = scope_grid (profile.settings);
  if (profile.settings.type == DT_COLORSPACE_SRGB)
    result.profile = _ ("sRGB");
  else if (profile.profile)
    result.profile = profile_name (*profile.profile);
  else
    for (const auto &[id, name] : files::profiles)
      if (id == profile.settings.type)
        result.profile = _ (name);
  auto size = source.codes.bounds ();
  if (selection)
    {
      // libs/histogram.c:157-160 rounds both excluded margins down
      const auto [a, b] = *selection;
      const int x = int (a.x * size.width), y = int (a.y * size.height);
      // a waveform needs one pixel even at the excluded right or bottom edge
      size.x += std::min (x, size.width - 1);
      size.y += std::min (y, size.height - 1);
      size.width -= x + int (size.width - b.x * size.width);
      size.height -= y + int (size.height - b.y * size.height);
      if (selected == mode::histogram && (!size.width || !size.height))
        return result;
      size.width = std::max (1, size.width);
      size.height = std::max (1, size.height);
    }
  const auto codes = selection ? source.codes.crop (size) : source.codes;
  if (selected == mode::histogram)
    {
      device_stats stats{ backend::cpu };
      device_chain chain (stats, memory_budget{ 1 << 20 }, stop);
      result.histogram = input_histogram (chain, codes);
      return result;
    }
  if (selected != mode::vectorscope)
    {
      const int extent = vertical ? size.height : size.width;
      const int step = (extent + 719) / 720, bins = (extent + step - 1) / step;
      const int width = vertical ? 160 : bins, height = vertical ? bins : 160;
      result.wave = Buffer<uint8_t, 3> ((width + 3) / 4 * 4, height, 3);
      result.wave.crop (0, 0, width);
      if (dt_hl_scope_wave_cpu (codes.raw (), step, vertical,
                                result.marks.empty () ? 8.f / 9 : 1.f,
                                result.wave.raw_buffer ()))
        throw std::runtime_error (_ ("cannot compute the waveform"));
    }
  if (selected == mode::vectorscope || selected == mode::split)
    {
      check_canceled (stop);
      _ring (result, profile, type, linear);
      for (auto group : samples
                            | std::views::chunk_by (
                                [] (const scope_point &a, const scope_point &b)
                                  { return a.target == b.target; }))
        {
          const int count = int (group.size ());
          auto swatches
              = image_buffer::allocate ({ 0, 0, count, 1 }, codes.format ());
          for (int i = 0; i < count; ++i)
            {
              for (int c = 0; c < 3; ++c)
                swatches (i, 0, c) = group[i].codes[c];
              swatches (i, 0, 3) = 1;
            }
          const auto positions
              = _coordinates ({ swatches, group.front ().target }, type);
          for (int i = 0; i < count; ++i)
            {
              const double x = positions (i, 0, 0), y = positions (i, 0, 1),
                           length = std::hypot (x, y);
              const double factor
                  = length ? _scale (length / result.radius, linear) / length
                           : 0;
              result.markers.push_back (
                  { x * factor, y * factor, group[i].kind });
            }
        }
      result.density = Buffer<uint8_t, 2> (diameter, diameter);
      // a point sits over the whole distribution, including in split mode
      const auto &density
          = size.width == 1 && size.height == 1 ? source.codes : codes;
      size = density.bounds ();
      if (size.width < 2 || size.height < 2)
        {
          result.density.fill (0);
          return result;
        }
      auto average = image_buffer::allocate (
          { 0, 0, size.width / 2, size.height / 2 }, codes.format ());
      if (dt_hl_scope_average_cpu (density.raw (), average.raw ()))
        throw std::runtime_error (_ ("cannot average scope samples"));
      auto xy = _coordinates ({ average, profile }, type);
      check_canceled (stop);
      const float gain
          = diameter * diameter / (30.f * size.width * size.height);
      if (dt_hl_vectorscope_cpu (xy.raw_buffer (), result.radius, gain,
                                 !linear, result.density.raw_buffer ()))
        throw std::runtime_error (_ ("cannot compute the vectorscope"));
    }
  return result;
}

static void
_text (cairo_t *cr, const std::string &label, double x, double y,
       bool right = false, bool above = false)
{
  g_autoptr (PangoLayout) layout = pango_cairo_create_layout (cr);
  g_autoptr (PangoFontDescription) font = pango_font_description_new ();
  pango_font_description_set_absolute_size (font, 9 * PANGO_SCALE);
  pango_layout_set_font_description (layout, font);
  pango_layout_set_text (layout, label.c_str (), -1);
  PangoRectangle ink;
  pango_layout_get_pixel_extents (layout, &ink, nullptr);
  cairo_set_source_rgb (cr, 1, 1, 1);
  cairo_move_to (cr, x - ink.x - (right ? ink.width : 0),
                 y - ink.y - (above ? ink.height : 0));
  pango_cairo_show_layout (cr, layout);
}

static void
_grid (cairo_t *cr, int w, int h, const graph &data, bool histogram,
       bool vertical)
{
  const auto line = [&] (double position, bool y, double weight, bool dashed)
    {
      constexpr double dash = 4;
      cairo_set_line_width (cr, .5 * weight);
      cairo_set_dash (cr, &dash, dashed, 0);
      cairo_set_source_rgb (cr, .24, .24, .24);
      const double x = position * w, row = (1 - position) * h;
      cairo_move_to (cr, y ? 0 : x, y ? row : 0);
      cairo_line_to (cr, y ? w : x, y ? row : h);
      cairo_stroke (cr);
    };
  cairo_save (cr);
  if (!data.marks.empty ())
    for (const auto &mark : data.marks)
      {
        const bool y = !histogram && !vertical;
        line (mark.position, y, mark.white || mark.peak ? 3 : 1, mark.white);
        _text (cr, mark.label, y ? 2 : mark.position * w + 2,
               y ? (1 - mark.position) * h - 2 : 2, false, y);
      }
  else if (histogram)
    for (int i = 1; i < 4; ++i)
      {
        line (i / 4., false, 1, false);
        line (i / 4., true, 1, false);
      }
  else
    for (int i = 1; i < 9; ++i)
      line (i / 9., !vertical, i == 8 ? 3 : i == 4 ? 2 : 1, i == 4 || i == 8);
  cairo_restore (cr);
}

static void
_histogram (cairo_t *cr, int w, int h, const scope_counts &values, bool linear,
            const std::array<bool, 3> &channels)
{
  if (!values.columns)
    return;
  const auto scale
      = [linear] (double n) { return linear ? n : std::log1p (n); };
  // zero is excluded from the RGB maximum (common/histogram.c)
  const double peak
      = scale (*std::ranges::max_element (values.values ().subspan (4)));
  if (!peak)
    return;
  constexpr std::array<std::array<int, 3>, 3> colors{
    { { 237, 30, 20 }, { 28, 235, 26 }, { 14, 14, 233 } }
  };
  cairo_push_group_with_content (cr, CAIRO_CONTENT_COLOR);
  cairo_set_operator (cr, CAIRO_OPERATOR_ADD);
  for (int c = 0; c < 3; ++c)
    if (channels[c])
      {
        cairo_move_to (cr, 0, h);
        for (int i = 0; i < scope_counts::bins; ++i)
          cairo_line_to (cr, w * i / 255.,
                         h - (h - 10) * scale (values.at (c, i)) / peak);
        cairo_line_to (cr, w, h);
        const auto [r, g, b] = colors[c];
        cairo_set_source_rgb (cr, r / 255., g / 255., b / 255.);
        cairo_fill (cr);
      }
  cairo_pop_group_to_source (cr);
  cairo_set_operator (cr, CAIRO_OPERATOR_ADD);
  cairo_paint_with_alpha (cr, .5);
}

static void
_wave (cairo_t *cr, int w, int h, graph &data, bool vertical, bool parade,
       const std::array<bool, 3> &channels)
{
  auto &wave = data.wave;
  const int width = wave.width (), height = wave.height ();
  auto *surface
      = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, width, height);
  auto *buffer = cairo_create (surface);
  if (parade)
    cairo_scale (buffer, vertical ? 1. : 1. / 3, vertical ? 1. / 3 : 1.);
  for (bool highlight : { false, true })
    {
      cairo_set_operator (buffer, highlight ? CAIRO_OPERATOR_HARD_LIGHT
                                            : CAIRO_OPERATOR_ADD);
      const double gray = highlight ? (parade ? .85 : .75) : 0;
      const double alpha
          = highlight ? (parade ? .65 : .35) : (parade ? .85 : .75);
      for (int c = 0; c < 3; ++c)
        if (parade || channels[c])
          {
            auto *mask = cairo_image_surface_create_for_data (
                &wave (0, 0, c), CAIRO_FORMAT_A8, width, height,
                wave.dim (1).stride ());
            cairo_set_source_rgba (buffer, c == 0 ? 1 : gray,
                                   c == 1 ? 1 : gray, c == 2 ? 1 : gray,
                                   alpha);
            cairo_mask_surface (buffer, mask,
                                parade && !vertical ? width * c : 0,
                                parade && vertical ? height * c : 0);
            cairo_surface_destroy (mask);
          }
    }
  cairo_destroy (buffer);
  if (!vertical)
    cairo_translate (cr, 0, h);
  cairo_scale (cr, double (w) / width, double (vertical ? h : -h) / height);
  cairo_set_operator (cr, CAIRO_OPERATOR_ADD);
  cairo_set_source_surface (cr, surface, 0, 0);
  cairo_paint (cr);
  cairo_surface_destroy (surface);
}

static void
_sectors (cairo_t *cr, const harmony_guide &guide, int width, bool linear)
{
  constexpr std::array half_width{ .5 / 12, .75 / 12, .25 / 12, 0. };
  const auto *rule = std::get_if<wheel_rule> (&guide);
  const auto nodes
      = rule ? sector_angles (*rule) : std::get<wheel_nodes> (guide).nodes;
  const auto span = [&] (int i, int j)
    {
      const double d = nodes.hue[j] - nodes.hue[i];
      return std::min (half_width[width], .5 * (d - std::floor (d)));
    };
  for (int i = 0; i < nodes.count; ++i)
    {
      const double center = nodes.hue[i];
      const double before = i && rule ? span (i - 1, i) : half_width[width];
      const double after
          = i + 1 < nodes.count && rule ? span (i, i + 1) : half_width[width];
      const bool long_ray
          = !rule
            || ((rule->rule == harmony_rule::analogous
                 || rule->rule == harmony_rule::analogous_complementary)
                    ? i == 1
                : (rule->rule == harmony_rule::dyad
                   || rule->rule == harmony_rule::tetrad)
                    ? i < 2
                    : i == 0);
      const double r = _scale (long_ray ? .8 : .5, linear);
      cairo_move_to (cr, 0, 0);
      cairo_arc (cr, 0, 0, r, (center - before) * turn,
                 (center + after) * turn);
      cairo_close_path (cr);
    }
}

static void
_vector (cairo_t *cr, int w, int h, graph &data, scope_space type, bool linear,
         double angle, const harmony_guide &guide, int width)
{
  const double radius = .5 * std::min (w, h) - 2;
  if (radius <= 0)
    return;
  cairo_translate (cr, w * .5, h * .5);
  cairo_rotate (cr, angle);
  cairo_scale (cr, radius, -radius);
  cairo_set_line_width (cr, 1 / radius);
  cairo_set_source_rgb (cr, .24, .24, .24);
  const double step = type == scope_space::luv ? 100 : .01;
  for (int i = 1; i <= std::ceil (data.radius / step); ++i)
    {
      cairo_arc (cr, 0, 0, _scale (step * i / data.radius, linear), 0, turn);
      cairo_stroke (cr);
    }
  auto *mesh = cairo_pattern_create_mesh ();
  for (int i = 0; i < ring_steps; ++i)
    {
      const auto &a = data.ring[i], &b = data.ring[(i + 1) % ring_steps];
      cairo_mesh_pattern_begin_patch (mesh);
      cairo_mesh_pattern_move_to (mesh, 0, 0);
      for (const auto *node : { &a, &b })
        {
          const double length = std::hypot (node->x, node->y);
          if (length)
            cairo_mesh_pattern_line_to (mesh, 2 * node->x / length,
                                        2 * node->y / length);
        }
      for (int j = 0; j < 4; ++j)
        {
          const auto &v = j < 2 ? a.color : b.color;
          cairo_mesh_pattern_set_corner_color_rgb (mesh, j, v[0], v[1], v[2]);
        }
      cairo_mesh_pattern_end_patch (mesh);
      cairo_line_to (cr, a.x, a.y);
    }
  cairo_close_path (cr);
  cairo_set_operator (cr, CAIRO_OPERATOR_ADD);
  cairo_push_group (cr);
  cairo_set_source (cr, mesh);
  cairo_stroke (cr);
  cairo_pop_group_to_source (cr);
  cairo_paint_with_alpha (cr, .4);
  for (int i = 0; i < ring_steps; i += ring_steps / 6)
    {
      const auto &v = data.ring[i];
      cairo_arc (cr, v.x, v.y, 2 / radius, 0, turn);
      cairo_set_source (cr, mesh);
      cairo_fill (cr);
    }
  auto *mask = cairo_image_surface_create_for_data (
      data.density.data (), CAIRO_FORMAT_A8, diameter, diameter, diameter);
  auto *pattern = cairo_pattern_create_for_surface (mask);
  cairo_matrix_t matrix;
  cairo_matrix_init_scale (&matrix, diameter / 2., diameter / 2.);
  cairo_matrix_translate (&matrix, 1., 1.);
  cairo_pattern_set_matrix (pattern, &matrix);
  if (type == scope_space::ryb
      && !std::holds_alternative<std::monostate> (guide))
    {
      _sectors (cr, guide, width, linear);
      cairo_set_source_rgb (cr, 1, 1, 1);
      cairo_stroke_preserve (cr);
      if (width != 3)
        {
          cairo_push_group_with_content (cr, CAIRO_CONTENT_ALPHA);
          cairo_set_source_rgba (cr, 1, 1, 1, .7);
          cairo_mask (cr, pattern);
          cairo_clip (cr);
          cairo_set_source_rgba (cr, 1, 1, 1, .3);
          cairo_mask (cr, pattern);
          cairo_pattern_destroy (pattern);
          pattern = cairo_pop_group (cr);
        }
      cairo_new_path (cr);
    }
  if (!data.markers.empty ())
    cairo_push_group (cr);
  cairo_set_source (cr, mesh);
  cairo_mask (cr, pattern);
  cairo_set_operator (cr, CAIRO_OPERATOR_HARD_LIGHT);
  cairo_set_source_rgba (cr, 1, 1, 1, .55);
  cairo_mask (cr, pattern);
  cairo_pattern_destroy (pattern);
  cairo_surface_destroy (mask);
  cairo_pattern_destroy (mesh);
  if (!data.markers.empty ())
    {
      cairo_pop_group_to_source (cr);
      cairo_paint_with_alpha (cr, .5);
    }
  cairo_set_operator (cr, CAIRO_OPERATOR_OVER);
  cairo_set_source_rgb (cr, .24, .24, .24);
  cairo_arc (cr, 0, 0, 3 / radius, 0, turn);
  cairo_fill (cr);
  cairo_set_line_width (cr, 1.5 / radius);
  cairo_set_source_rgb (cr, 1, 1, 1);
  for (const auto &[x, y, kind] : data.markers)
    {
      using enum scope_point::role;
      const double r = kind == primary ? 3 : kind == selected ? 6 : 4;
      cairo_arc (cr, x, y, r / radius, 0, turn);
      if (kind == live)
        cairo_stroke (cr);
      else
        cairo_fill (cr);
    }
}
}

struct scopes::state : std::enable_shared_from_this<state>
{
  struct editing
  {
    darkroom &room;
    GtkDropDown *selector;
  };
  settings_store *prefs;
  work_queue &workers;
  std::optional<editing> editor;
  std::shared_ptr<const render_frame> preview;
  gtk::owned<GtkOverlay> overlay
      = gtk::hold (GTK_OVERLAY (gtk_overlay_new ()));
  GtkWidget *area{}, *tools{}, *scale{}, *orient{}, *color{}, *harmony{},
      *distribution{};
  std::array<GtkWidget *, 3> buttons{};
  gtk::connections links;
  mode selected = mode::off;
  scope_space type = scope_space::luv;
  bool vertical = false, histogram_linear = false, vector_linear = false;
  std::array<bool, 3> channels{};
  double angle = 0;
  int height = 180;
  std::optional<bool> black;
  harmony_guide guide{};
  int rotation = 0, width = 0;
  std::optional<version_id> version;
  std::string storage;
  harmony_panel_services service{};
  std::function<void (const harmony_guide &)> publish;
  std::optional<instance_id> focused;
  std::optional<graph> reading{};
  std::optional<job<graph>> pending;
  std::weak_ptr<const render_frame> source;
  std::vector<scope_point> points;
  std::optional<sample_box> selection;
  std::vector<GtkWidget *> icons;
  gtk::wakeup done{ [this] { finish (); } };
  struct adjustment
  {
    std::shared_ptr<bound_image> image;
    exposure_settings start;
    exposure_field field;
    bauhaus::limits bounds;
    std::optional<gesture> token;
    double value, last;
  };
  std::optional<adjustment> drag;

  state (settings_store *p, work_queue &w, std::optional<editing> e = {})
      : prefs (p), workers (w), editor (e)
  {
  }

  std::shared_ptr<const render_frame>
  current () const
  {
    return editor ? editor->room.panel_frame () : preview;
  }

  void
  select (mode choice)
  {
    if (editor)
      gtk_drop_down_set_selected (editor->selector, unsigned (choice));
    else
      {
        prefs->set (inspection::mode, int (choice));
        refresh ();
      }
  }

  std::string
  get (const char *section, const std::string &key) const
  {
    return prefs ? prefs->text (section, key) : std::string{};
  }

  void
  set (const char *section, const std::string &key,
       const std::string &value) const
  {
    if (prefs)
      prefs->set_text (section, key, value);
  }

  bool
  vectors () const
  {
    return selected == mode::vectorscope || selected == mode::split;
  }
  bool
  waves () const
  {
    return selected == mode::waveform || selected == mode::parade
           || selected == mode::split;
  }

  void
  update ()
  {
    const bool histogram = selected == mode::histogram;
    gtk_widget_set_visible (scale, histogram);
    gtk_widget_set_visible (orient, waves ());
    gtk_widget_set_visible (distribution, vectors ());
    gtk_widget_set_visible (color, vectors ());
    gtk_widget_set_visible (harmony, gtk_widget_get_visible (tools)
                                         && vectors ()
                                         && type == scope_space::ryb);
    for (auto *button : buttons)
      gtk_widget_set_visible (button, histogram || selected == mode::waveform);
    for (auto *icon : icons)
      gtk_widget_queue_draw (icon);
    gtk_widget_queue_draw (area);
  }

  void
  write (harmony_guide value, bool user)
  {
    guide = std::move (value);
    const auto *rule = std::get_if<wheel_rule> (&guide);
    if (rule)
      rotation = rule->rotation;
    if (version && !std::holds_alternative<wheel_nodes> (guide))
      set (wheel, storage,
           std::format ("{} {} {}", rule ? int (rule->rule) + 1 : 0, rotation,
                        width));
    update ();
    if (user && publish)
      {
        const auto send = publish;
        send (guide);
      }
  }

  void
  select_guide (int delta)
  {
    const auto *current = std::get_if<wheel_rule> (&guide);
    const int count = int (harmony_rule::custom) + 1;
    const int n
        = ((current ? int (current->rule) + 1 : 0) + delta + count) % count;
    write (n ? harmony_guide{ wheel_rule{ harmony_rule (n - 1), rotation } }
             : harmony_guide{},
           true);
  }

  void
  rotate (int delta, GdkModifierType mods)
  {
    if (mods & GDK_ALT_MASK)
      return select_guide (delta);
    const bool fine = mods & GDK_CONTROL_MASK;
    if (mods & GDK_SHIFT_MASK)
      width = (width + delta + 4) % 4;
    else if (auto *custom = std::get_if<wheel_nodes> (&guide))
      for (int i = 0; i < custom->nodes.count; ++i)
        {
          auto &h = custom->nodes.hue[i];
          h = std::fmod (1.f + h + delta * (fine ? 1.f : 15.f) / 360.f, 1.f);
        }
    else
      {
        rotation = (360
                    + (fine ? rotation + delta
                            : 15 * ((rotation + 7) / 15 + delta)))
                   % 360;
        if (auto *rule = std::get_if<wheel_rule> (&guide))
          rule->rotation = rotation;
      }
    set (wheel, "harmony_rotation", std::to_string (rotation));
    set (wheel, "harmony_width", std::to_string (width));
    write (guide, true);
  }

  void
  change_space (scope_space value)
  {
    if (type == value)
      return;
    type = value;
    set (group, "vectorscope", spaces[int (type)]);
    refresh (true);
  }

  void
  services ()
  {
    service.read_guide = [this] { return guide; };
    service.write_guide
        = [this] (harmony_guide value) { write (std::move (value), false); };
    service.reveal_scope = [this] (bool sync)
      {
        if (sync)
          change_space (scope_space::ryb);
        if (!sync || selected != mode::split)
          select (mode::vectorscope);
      };
    service.watch_scope
        = [this] (instance_id id, std::function<void (bool)> focus,
                  std::function<void (const harmony_guide &)> notify)
      {
        auto apply = [this, id, focus = std::move (focus),
                      notify = std::move (notify),
                      previous = std::optional<bool>{}] () mutable
          {
            const bool active = editor->room.panels ()
                                && editor->room.panels ()->focused () == id;
            if (active == previous)
              return;
            previous = active;
            if (active)
              {
                focused = id;
                publish = notify;
              }
            else if (focused == id)
              {
                focused.reset ();
                publish = {};
              }
            focus (active);
          };
        apply ();
        auto link = std::make_shared<gtk::connection> (
            gtk::connect (editor->room.window (), "notify::focus-widget",
                          std::move (apply)));
        return [weak = weak_from_this (), id, link]
          {
            *link = {};
            if (auto s = weak.lock (); s && s->focused == id)
              {
                s->publish = {};
                s->focused.reset ();
              }
          };
      };
  }

  void
  finish ()
  {
    if (auto completed = take_finished (pending))
      {
        const auto frame = source.lock ();
        if (frame && current () == frame && gtk_widget_get_mapped (area))
          {
            reading = completed->get ();
            gtk_widget_queue_draw (area);
          }
        else
          source.reset ();
      }
  }

  void
  cancel (bool clear = true)
  {
    if (pending)
      pending->cancel ();
    pending.reset ();
    source.reset ();
    if (clear)
      reading.reset ();
  }

  void
  refresh (bool force = false)
  {
    const auto frame = current ();
    const auto next
        = editor ? mode (gtk_drop_down_get_selected (editor->selector))
                 : mode (prefs->get (inspection::mode));
    if (const auto image = editor ? editor->room.current () : nullptr;
        image && image->document.version ().id != version)
      {
        version = image->document.version ().id;
        storage = std::to_string (version->value) + "-";
        for (const auto b : image->document.editor.current ()->source.bytes)
          storage += std::format ("{:02x}", b);
        guide = {};
        width = prefs ? prefs->get (setting<int>{ wheel, "harmony_width", "",
                                                  0, 0, 3 })
                      : 0;
        rotation = prefs ? prefs->get (setting<int>{ wheel, "harmony_rotation",
                                                     "", 0, 0, 359 })
                         : 0;
        std::istringstream saved (get (wheel, storage));
        int rule = 0, offset = 0, span = 0;
        if (saved >> rule >> offset >> span && rule > 0
            && rule <= int (harmony_rule::custom) && offset >= 0
            && offset < 360 && span >= 0 && span < 4)
          {
            width = span;
            rotation = offset;
            guide = wheel_rule{ harmony_rule (rule - 1), rotation };
          }
      }
    if (!force && selected == next && frame && source.lock () == frame)
      return;
    // retain the last complete scope between successive camera frames
    cancel (editor || !frame || selected != next);
    selected = next;
    update ();
    if (!gtk_widget_get_mapped (area) || selected < mode::histogram || !frame
        || !frame->scope)
      return;
    source = frame;
    pending = workers.submit (
        [ticket = source, mode = selected, transpose = vertical,
         color_space = type, linear = vector_linear, markers = points,
         region = selection] (std::stop_token stop)
          {
            const auto owner = ticket.lock ();
            if (!owner)
              throw job_canceled{};
            return _measure (*owner->scope, mode, transpose, color_space,
                             linear, markers, region, stop);
          },
        done.remote ());
  }

  bool
  y_axis () const
  {
    return waves () && !vertical;
  }
  double
  position (pointer_sample p) const
  {
    return y_axis () ? 1 - p.y / gtk_widget_get_height (area)
                     : p.x * (selected == mode::split ? 2 : 1)
                           / gtk_widget_get_width (area);
  }

  std::optional<bool>
  hit (pointer_sample p) const
  {
    if (selected == mode::vectorscope
        || (selected == mode::split
            && p.x >= .5 * gtk_widget_get_width (area)))
      return {};
    return position (p) < (waves () ? 2. / 9 : .2);
  }

  void
  end (bool canceled)
  {
    auto current = std::exchange (drag, {});
    if (!current)
      return;
    const auto &a = *current;
    // a previously absent exposure is inserted at its final value in one undo
    // step
    if (a.token)
      a.image->actions.send (a.token->session, end_drag{ *a.token, canceled });
    else if (!canceled && editor->room.current () == a.image
             && a.value != exposure_value (a.start, a.field))
      editor->room.add_operation (
          present (change_exposure (a.start, a.field, float (a.value), {})));
    gtk_widget_set_cursor_from_name (area, black ? "grab" : "default");
  }

  void
  begin (pointer_sample p)
  {
    auto &room = editor->room;
    auto image = room.current ();
    const auto pick = hit (p);
    if (!image || !pick)
      return;
    auto &editor = image->document.editor;
    const auto snapshot = editor.current ();
    // the exposure proxy prefers enabled, then unmasked, then first
    // (develop/imageop.c:4486)
    auto candidates = snapshot->stack
                      | std::views::filter (
                          [] (const instance &item)
                            { return item.params.is<exposure_settings> (); });
    const auto i = std::ranges::max_element (
        candidates, {},
        [] (const instance &item)
          {
            return std::pair{ item.enabled,
                              !item.blend_enabled || !item.coverage };
          });
    const bool exists = i != candidates.end ();
    const auto start = exists ? i->params.as<exposure_settings> ()
                              : room.new_settings (exposure_settings::name)
                                    .as<exposure_settings> ();
    const char *key = *pick ? "black" : start.deflicker ? "target" : "ev";
    const auto field = present (exposure_key (key));
    std::optional<gesture> token;
    if (exists)
      {
        token = image->actions.begin (editor.id (), i->id, field);
        if (!token)
          return;
      }
    auto *control = exists && room.panels ()
                        ? room.panels ()->field (i->id, key)
                        : nullptr;
    drag.emplace (
        image, start, field,
        control ? bauhaus::visible_limits (control)
                : field_limits (slider_spec (exposure_settings::name, key)),
        token, exposure_value (start, field), position (p));
    gtk_widget_set_cursor_from_name (area, "grabbing");
  }

  void
  adjust (pointer_sample p, std::optional<double> steps = {})
  {
    if (!drag)
      return;
    auto &a = *drag;
    const auto &limits = a.bounds;
    const double sign = a.field == exposure_field::black ? -1 : 1;
    if (steps)
      a.value = *steps
                    ? limits.stepped (a.value, sign * *steps, limits.soft_min,
                                      limits.soft_max, p.modifiers)
                    : limits.reset;
    else
      {
        const double gain = p.modifiers & GDK_SHIFT_MASK     ? 10
                            : p.modifiers & GDK_CONTROL_MASK ? .1
                                                             : 1;
        const double delta
            = position (p) - std::exchange (a.last, position (p));
        if (!delta)
          return;
        a.value = std::clamp (
            limits.quantize (a.value
                             + gain * sign * delta
                                   * (limits.soft_max - limits.soft_min)),
            limits.min, limits.max);
      }
    if (a.token)
      a.image->actions.send (a.token->session,
                             set_exposure{ a.token->instance, a.field,
                                           float (a.value), a.token });
  }

  void
  draw (cairo_t *cr, int w, int h)
  {
    const int part = selected == mode::split ? w / 2 : w;
    cairo_set_source_rgb (cr, .37, .37, .37);
    cairo_paint (cr);
    if (!reading)
      return;
    auto &data = *reading;
    if (selected != mode::vectorscope)
      {
        cairo_save (cr);
        cairo_rectangle (cr, 0, 0, part, h);
        cairo_clip (cr);
        if (black)
          {
            const double split = waves () ? 2. / 9 : .2;
            cairo_set_source_rgba (cr, .5, .5, .5, .5);
            if (y_axis ())
              cairo_rectangle (cr, 0, *black ? h * (1 - split) : 0, part,
                               *black ? h * split : h * (1 - split));
            else
              cairo_rectangle (cr, *black ? 0 : part * split, 0,
                               *black ? part * split : part * (1 - split), h);
            cairo_fill (cr);
          }
        _grid (cr, part, h, data, selected == mode::histogram, vertical);
        if (selected == mode::histogram)
          _histogram (cr, part, h, data.histogram, histogram_linear, channels);
        else
          _wave (cr, part, h, data, vertical, selected == mode::parade,
                 channels);
        cairo_restore (cr);
      }
    if (vectors ())
      {
        cairo_save (cr);
        cairo_translate (cr, w - part, 0);
        cairo_rectangle (cr, 0, 0, part, h);
        cairo_clip (cr);
        _vector (cr, part, h, data, type, vector_linear, angle, guide, width);
        cairo_restore (cr);
        if (type == scope_space::ryb && gtk_widget_get_visible (tools)
            && std::holds_alternative<wheel_rule> (guide))
          _text (cr, std::format ("{}°", rotation), w - part + 4, h - 4, false,
                 true);
      }
    _text (cr, data.profile, w - 3, h - 3, true, true);
    cairo_set_line_width (cr, .5);
    cairo_rectangle (cr, 0, 0, w, h);
    cairo_set_source_rgb (cr, .24, .24, .24);
    cairo_stroke (cr);
  }

  GtkWidget *
  button (GtkWidget *row, const char *tip, std::function<void ()> activate,
          std::function<void (cairo_t *)> draw_icon)
  {
    auto *item = drawing_area (
        tip, 18, 18,
        [weak = weak_from_this (),
         draw_icon = std::move (draw_icon)] (const paint_context &p)
          {
            if (auto self = weak.lock ())
              {
                auto *cr = p.cr;
                const bool hot = (p.state & GTK_STATE_FLAG_PRELIGHT) != 0;
                cairo_set_source_rgba (cr, hot ? .8 : .35, hot ? .8 : .35,
                                       hot ? .8 : .35, .8);
                cairo_paint (cr);
                cairo_translate (cr, p.width * .5, p.height * .5);
                cairo_set_line_width (cr, 1.);
                cairo_set_source_rgb (cr, 1, 1, 1);
                draw_icon (cr);
              }
          },
        GTK_ACCESSIBLE_ROLE_BUTTON);
    icons.push_back (item);
    gtk_widget_set_tooltip_text (item, tip);
    gtk_box_append (GTK_BOX (row), item);
    bind_input (item, { .click = [weak = weak_from_this (),
                                  activate
                                  = std::move (activate)] (pointer_sample, int)
                          {
                            if (auto self = weak.lock ())
                              activate ();
                          } });
    return item;
  }

  void
  add_buttons ()
  {
    auto *modes = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
    auto *options = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
    auto *rules = gtk_box_new (GTK_ORIENTATION_VERTICAL, 1);
    harmony = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (harmony),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (harmony), rules);
    gtk_widget_set_margin_top (harmony, 24);
    gtk_widget_set_margin_end (harmony, 4);
    gtk_widget_set_visible (harmony, false);
    gtk_widget_set_halign (harmony, GTK_ALIGN_END);
    auto *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_box_append (GTK_BOX (bar), modes);
    gtk_widget_set_hexpand (modes, true);
    gtk_box_append (GTK_BOX (bar), options);
    gtk_box_append (GTK_BOX (tools), bar);
    gtk_overlay_add_overlay (overlay.get (), harmony);

    constexpr std::array types{ mode::vectorscope, mode::waveform, mode::split,
                                mode::parade, mode::histogram };
    constexpr std::array tips{ N_ ("vectorscope"), N_ ("waveform"),
                               N_ ("split"), N_ ("RGB parade"),
                               N_ ("histogram") };
    for (int i = 0; i < int (types.size ()); ++i)
      {
        const auto choice = types[i];
        button (
            modes, _ (tips[i]), [this, choice] { select (choice); },
            [this, choice] (cairo_t *cr)
              {
                cairo_set_source_rgba (cr, 1, 1, 1,
                                       selected == choice ? 1. : .5);
                if (choice == mode::vectorscope)
                  {
                    cairo_rotate (cr, .5);
                    cairo_scale (cr, 1, .45);
                    cairo_arc (cr, 0, 0, 8, 0, turn);
                    cairo_fill (cr);
                  }
                else if (choice == mode::histogram)
                  {
                    cairo_move_to (cr, -8, 6);
                    cairo_curve_to (cr, 0, 6, -3, -6, 0, -6);
                    cairo_curve_to (cr, 3, -6, 0, 6, 8, 6);
                    cairo_fill (cr);
                  }
                else
                  for (int j = 0; j < 3; ++j)
                    {
                      if (choice == mode::parade)
                        cairo_set_source_rgba (cr, j == 0, j == 1, j == 2,
                                               selected == choice ? .9 : .45);
                      cairo_rectangle (cr, 5 * j - 7, -5, 4, 10);
                      cairo_fill (cr);
                      if (choice == mode::split && j == 0)
                        {
                          cairo_arc (cr, 4, 0, 4, 0, turn);
                          cairo_fill (cr);
                          break;
                        }
                    }
              });
      }

    orient = button (
        options, _ ("switch waveform orientation"),
        [this]
          {
            vertical = !vertical;
            set (group, "orient", vertical ? "vertical" : "horizontal");
            refresh (true);
          },
        [this] (cairo_t *cr)
          {
            if (vertical)
              cairo_rotate (cr, turn * .25);
            cairo_move_to (cr, -6, 5);
            cairo_line_to (cr, 0, -6);
            cairo_line_to (cr, 6, 5);
            cairo_stroke (cr);
          });
    const auto scale_icon = [] (cairo_t *cr, bool linear)
      {
        cairo_move_to (cr, -6, 6);
        if (linear)
          cairo_line_to (cr, 6, -6);
        else
          cairo_curve_to (cr, -6, -2, 0, -6, 6, -6);
        cairo_stroke (cr);
      };
    scale = button (
        options, _ ("switch histogram scale"),
        [this]
          {
            histogram_linear = !histogram_linear;
            set (group, "histogram",
                 histogram_linear ? "linear" : "logarithmic");
            update ();
          },
        [this, scale_icon] (cairo_t *cr)
          { scale_icon (cr, histogram_linear); });
    distribution = button (
        options, _ ("switch vectorscope scale"),
        [this]
          {
            vector_linear = !vector_linear;
            set (wheel, "scale", vector_linear ? "linear" : "logarithmic");
            refresh (true);
          },
        [this, scale_icon] (cairo_t *cr) { scale_icon (cr, vector_linear); });
    color = button (
        options, _ ("switch vectorscope color space"),
        [this] { change_space (scope_space ((int (type) + 1) % 3)); },
        [this] (cairo_t *cr)
          {
            if (type == scope_space::ryb)
              for (int i = 0; i < 3; ++i)
                {
                  cairo_set_source_rgb (cr, i != 2, i == 1, i == 2);
                  cairo_move_to (cr, 0, 0);
                  cairo_arc (cr, 0, 0, 8, turn * (i / 3. - .416667),
                             turn * ((i + 1) / 3. - .416667));
                  cairo_fill (cr);
                }
            else
              _text (cr, spaces[int (type)], -8, -4);
          });
    const auto &labels
        = operation (colorharmonizer_settings::name).fields.front ().choices;
    for (int i = 0; i < int (harmony_rule::custom); ++i)
      {
        const auto rule = harmony_rule (i);
        button (
            rules, _ (labels[i]),
            [this, rule]
              {
                const auto *current = std::get_if<wheel_rule> (&guide);
                if (current && current->rule == rule)
                  write ({}, true);
                else
                  write (wheel_rule{ rule, rotation }, true);
              },
            [this, rule, orientation = angle] (cairo_t *cr)
              {
                const auto *current = std::get_if<wheel_rule> (&guide);
                cairo_rotate (cr, orientation);
                cairo_scale (cr, 8, -8);
                cairo_set_line_width (cr, .1);
                cairo_arc (cr, 0, 0, .9, 0, turn);
                cairo_stroke (cr);
                _sectors (cr, wheel_rule{ rule, 0 }, 0, true);
                if (current && current->rule == rule)
                  cairo_fill (cr);
                else
                  cairo_stroke (cr);
              });
      }
    for (int c = 0; c < 3; ++c)
      {
        channels[c] = get (group, channel_keys[c]) != "false";
        buttons[c] = button (
            options, _ (channel_names[c]),
            [this, c]
              {
                channels[c] = !channels[c];
                set (group, channel_keys[c], channels[c] ? "true" : "false");
                update ();
              },
            [this, c] (cairo_t *cr)
              {
                cairo_set_source_rgba (cr, c == 0, c == 1, c == 2,
                                       channels[c] ? .75 : .2);
                cairo_paint (cr);
              });
      }
  }

  static void
  measure (GtkWidget *area, GtkOrientation direction, int, int *minimum,
           int *natural, int *, int *)
  {
    auto *graph = GTK_DRAWING_AREA (area);
    if (direction == GTK_ORIENTATION_HORIZONTAL)
      *minimum = *natural = gtk_drawing_area_get_content_width (graph);
    else
      {
        // the preferred graph height must not push the filmstrip offscreen
        *minimum = 100;
        *natural = gtk_drawing_area_get_content_height (graph);
      }
  }

  void
  init ()
  {
    auto *container = GTK_WIDGET (overlay.get ());
    const auto size = setting<int>{ group, "graphheight", "", 180, 100, 300 };
    if (prefs)
      height = prefs->get (size);
    angle = (prefs ? prefs->get (
                         setting<int>{ wheel, "angle", "", 270, -360, 360 })
                   : 270)
            * turn / 360;
    vertical = get (group, "orient") == "vertical";
    histogram_linear = get (group, "histogram") == "linear";
    vector_linear = get (wheel, "scale") == "linear";
    for (int i = 0; i < int (spaces.size ()); ++i)
      if (get (group, "vectorscope") == spaces[i])
        type = scope_space (i);

    area = snapshot_area (_ ("RGB scope"), 140, height,
                          [weak = weak_from_this ()] (GtkSnapshot *snapshot,
                                                      int w, int h, int scale)
                            {
                              if (auto s = weak.lock ())
                                snapshot_raster (snapshot, w, h, scale,
                                                 [&] (cairo_t *cr)
                                                   { s->draw (cr, w, h); });
                            });
    gtk_widget_set_layout_manager (
        area, gtk_custom_layout_new (
                  nullptr, gtk::entry<measure>,
                  gtk::entry<+[] (GtkWidget *, int, int, int) {}>));
    gtk_overlay_set_child (overlay.get (), area);
    tools = gtk_box_new (GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_valign (tools, GTK_ALIGN_START);

    gtk_widget_set_visible (tools, false);
    gtk_widget_set_margin_start (tools, 4);
    gtk_widget_set_margin_top (tools, 4);
    gtk_widget_set_margin_end (tools, 4);
    gtk_overlay_add_overlay (overlay.get (), tools);
    add_buttons ();

    links.push_back (gtk::connect (area, "map", [this] { refresh (); }));
    links.push_back (gtk::connect (area, "unmap", [this] { cancel (); }));
    bind_input (container, { .motion =
                                 [this] (pointer_sample)
                               {
                                 if (!gtk_widget_get_visible (tools))
                                   {
                                     gtk_widget_set_visible (tools, true);
                                     update ();
                                   }
                               },
                             .leave =
                                 [this]
                               {
                                 gtk_widget_set_visible (tools, false);
                                 gtk_widget_set_visible (harmony, false);
                                 gtk_widget_queue_draw (area);
                               } });
    if (!editor)
      return;
    services ();
    links.push_back (gtk::connect (editor->selector, "notify::selected",
                                   [this] { refresh (); }));
    bind_input (
        area,
        { .drag =
              [this] (drag_phase phase, pointer_sample p)
            {
              if (phase == drag_phase::begin)
                begin (p);
              else if (phase == drag_phase::cancel)
                end (true);
              else
                {
                  adjust (p);
                  if (phase == drag_phase::end)
                    end (false);
                }
            },
          .motion =
              [this] (pointer_sample p)
            {
              if (drag)
                return;
              black = hit (p);
              gtk_widget_set_cursor_from_name (area,
                                               black ? "grab" : "default");
              gtk_widget_set_tooltip_text (
                  area, !black
                            ? _ ("scroll to rotate the harmony, ctrl for 1°, "
                                 "shift to change width, alt to change rule")
                        : *black ? _ ("drag or scroll to adjust the black "
                                      "point, double-click to reset")
                                 : _ ("drag or scroll to adjust exposure, "
                                      "double-click to reset"));
              gtk_widget_queue_draw (area);
            },
          .leave =
              [this]
            {
              black.reset ();
              gtk_widget_queue_draw (area);
            },
          .scroll =
              [this, size] (pointer_sample p, double dx, double dy)
            {
              const double delta = std::abs (dx) > std::abs (dy) ? -dx : dy;
              if ((p.modifiers & GDK_SHIFT_MASK)
                  && (p.modifiers & GDK_ALT_MASK))
                {
                  height = std::clamp (height - int (delta) * 10, size.minimum,
                                       size.maximum);
                  if (prefs)
                    prefs->set (size, height);
                  gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (area),
                                                       height);
                }
              else if (!hit (p))
                rotate (
                    int (std::clamp ((p.modifiers & GDK_ALT_MASK)
                                             && std::abs (dx) > std::abs (dy)
                                         ? dx
                                         : delta,
                                     -1., 1.)),
                    p.modifiers);
              else if (!drag)
                {
                  begin (p);
                  adjust (p, -delta);
                  end (false);
                }
              return true;
            },
          .double_click =
              [this] (pointer_sample p)
            {
              begin (p);
              adjust (p, 0.);
              end (false);
            },
          .discrete = true });
  }
};

scopes::scopes (darkroom &room, settings_store *preferences,
                work_queue &workers, GtkDropDown *mode)
    : panel (std::make_shared<state> (preferences, workers,
                                      state::editing{ room, mode }))
{
  panel->init ();
}

scopes::scopes (settings_store &preferences, work_queue &workers)
    : panel (std::make_shared<state> (&preferences, workers))
{
  panel->init ();
}

void
scopes::show (std::shared_ptr<const render_frame> frame)
{
  panel->preview = std::move (frame);
  panel->refresh ();
}

scopes::~scopes ()
{
  panel->cancel ();
  unbind_input (panel->area);
  unbind_input (widget ());
}

GtkWidget *
scopes::widget () const
{
  return GTK_WIDGET (panel->overlay.get ());
}
void
scopes::refresh ()
{
  panel->refresh ();
}
void
scopes::samples (std::vector<scope_point> values, const sample_box *selection)
{
  const auto &old = panel->selection;
  const bool changed = selection ? !old || old->start != selection->start
                                       || old->end != selection->end
                                 : old.has_value ();
  if (!changed && values == panel->points)
    return;
  panel->selection = selection ? std::optional (*selection) : std::nullopt;
  panel->points = std::move (values);
  if (changed || panel->vectors ())
    panel->refresh (true);
}

const ops::harmony_panel_services *
scopes::services () const
{
  return &panel->service;
}
}
