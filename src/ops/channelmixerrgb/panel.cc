/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/panel.hpp"
#include "core/work_queue.h"
#include "ir/prepare.h"
#include "ops/channelmixerrgb/presets.h"
#include "ops/rawprepare/settings.h"
#include "runtime/analysis.h"
#include "runtime/camera.h"
#include "runtime/camera_profile.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/module_defaults.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
channelmixerrgb_actions ()
{
  static constexpr std::array tabs{
    tab_element ("page/CAT", N_ ("CAT")),
    tab_element ("page/R", N_ ("R")),
    tab_element ("page/G", N_ ("G")),
    tab_element ("page/B", N_ ("B")),
    tab_element ("page/colorfulness", N_ ("colorfulness")),
    tab_element ("page/brightness", N_ ("brightness")),
    tab_element ("page/gray", N_ ("gray"))
  };
  return tabs;
}

namespace
{
using namespace calibration;
using s = channelmixerrgb_settings;
using lamp = scene_illuminant;
using space = calibration_space;

constexpr auto group = "darkroom/modules/channelmixerrgb";
const setting<int> _page{
  "plugins/darkroom/channelmixerrgb", "gui_page", N_ ("page"), 0, 0, 6
};
const setting<bool> _expanded{ "plugins/darkroom/channelmixerrgb",
                               "expand_picker_mapping",
                               N_ ("area color mapping"), false };
const setting<bool> _mix{ group, "use_mixing",
                          N_ ("take channel mixing into account"), true };
const setting<double> _l{ group, "lightness", N_ ("lightness"), 50, 0, 100 },
    _h{ group, "hue", N_ ("hue"), 0, 0, 360 },
    _c{ group, "chroma", N_ ("chroma"), 0, 0, 128 };
const setting<int> _chart{ group, "colorchecker", N_ ("chart"), 0, 0, 4 },
    _strategy{ group, "optimization", N_ ("optimize for"), 0, 0, 7 };
const setting<double> _scale{ group, "safety", N_ ("patch scale"), .5, 0, 1 };

GtkWidget *
_append (GtkWidget *box, GtkWidget *w)
{
  gtk_box_append (GTK_BOX (box), w);
  return w;
}
GtkWidget *
_column ()
{
  return gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
}

GtkWidget *
_expander (const char *title)
{
  auto *section = gtk_expander_new (title);
  auto *label = gtk_expander_get_label_widget (GTK_EXPANDER (section));
  gtk_label_set_wrap (GTK_LABEL (label), true);
  return section;
}

cmsVEC3
_xyz (const cmsCIELCh &lch)
{
  cmsCIELab lab;
  cmsCIEXYZ xyz;
  cmsLCh2Lab (&lab, &lch);
  cmsLab2XYZ (nullptr, &xyz, &lab);
  return { { xyz.X, xyz.Y, xyz.Z } };
}

cmsCIELCh
_lch (const cmsVEC3 &v)
{
  const cmsCIEXYZ xyz{ v.n[0], v.n[1], v.n[2] };
  cmsCIELab lab;
  cmsCIELCh result;
  cmsXYZ2Lab (nullptr, &lab, &xyz);
  cmsLab2LCh (&result, &lab);
  return result;
}

GdkRGBA
_swatch (const cmsVEC3 &v)
{
  const auto rgb = applied (
      matrix_of (working_profile (DT_COLORSPACE_LIN_REC709).from_xyz), v);
  const auto code = [] (double x)
    {
      return float (x <= .0031308
                        ? 12.92 * std::max (0., x)
                        : 1.055 * std::pow (std::min (1., x), 1 / 2.4) - .055);
    };
  return { code (rgb.n[0]), code (rgb.n[1]), code (rgb.n[2]), 1 };
}

std::optional<xy>
_white (const std::optional<triple> &xyz)
{
  if (!xyz)
    return {};
  const auto [x, y, z] = *xyz;
  return xy{ x / (x + y + z), y / (x + y + z) };
}

GdkRGBA
_color (xy w)
{
  if (w.y <= 0)
    return {};
  const auto rgb = applied (
      matrix_of (working_profile (DT_COLORSPACE_LIN_REC709).from_xyz),
      { { w.x / w.y, 1, (1 - w.x - w.y) / w.y } });
  const auto peak = std::max ({ rgb.n[0], rgb.n[1], rgb.n[2] });
  const auto level
      = [&] (int j) { return float (std::max (0., rgb.n[j]) / peak); };
  return { level (0), level (1), level (2), 1 };
}

const char *
_model (lamp type)
{
  return type == lamp::daylight     ? _ ("daylight")
         : type == lamp::black_body ? _ ("black body")
                                    : _ ("invalid");
}

char *
_normalization (const checker_result &result, const edit &image,
                instance_id id, exposure_facts facts)
{
  const auto exposure = result.exposure (image, id, facts);
  if (exposure)
    return g_strdup_printf (
        _ ("exposure compensation: %+.2f EV\nblack offset: %+.4f"),
        exposure->ev, exposure->black);
  if (exposure.error () == normalization_error::upstream)
    return g_strdup (_ ("not available: exposure has several instances, a "
                        "mask or blending, or is in automatic mode"));
  return g_strdup (
      _ ("not available: the fitted values cannot be set in exposure"));
}

void
_report (GtkLabel *label, const checker_result &result, const edit &image,
         instance_id id, exposure_facts facts)
{
  const auto [mean, maximum] = result.output;
  const auto *quality = mean <= 1.2   ? _ ("very good")
                        : mean <= 2.3 ? _ ("good")
                        : mean <= 3.4 ? _ ("passable")
                                      : _ ("bad");
  g_autofree char *normalization = _normalization (result, image, id, facts);
  if (result.profile)
    {
      const auto &p = *result.profile;
      const auto [temperature, model] = correlated_temperature ({ p.x, p.y });
      g_autofree char *text = g_markup_printf_escaped (
          _ ("<b>Profile quality report: %s</b>\n"
             "input ΔE: avg. %.2f; max. %.2f\n"
             "WB ΔE: avg. %.2f; max. %.2f\n"
             "output ΔE: avg. %.2f; max. %.2f\n\n"
             "<b>Profile data</b>\n"
             "illuminant: %.0f K (%s)\n"
             "matrix in adaptation space:\n"
             "<tt>%+.4f  %+.4f  %+.4f\n"
             "%+.4f  %+.4f  %+.4f\n"
             "%+.4f  %+.4f  %+.4f</tt>\n\n"
             "<b>Normalization values</b>\n%s"),
          quality, result.input.mean, result.input.maximum,
          result.balanced.mean, result.balanced.maximum, mean, maximum,
          temperature, _model (model), p.red[0], p.red[1], p.red[2],
          p.green[0], p.green[1], p.green[2], p.blue[0], p.blue[1], p.blue[2],
          normalization);
      gtk_label_set_markup (label, text);
    }
  else
    {
      g_autofree char *text
          = g_markup_printf_escaped (_ ("<b>Profile quality report: %s</b>\n"
                                        "output ΔE: avg. %.2f; max. %.2f\n\n"
                                        "<b>Normalization values</b>\n%s"),
                                     quality, mean, maximum, normalization);
      gtk_label_set_markup (label, text);
    }
}

void
_validate_icon (cairo_t *cr)
{
  cairo_move_to (cr, .3, 1);
  cairo_curve_to (cr, .14, .91, .03, .12, .18, 0);
  cairo_curve_to (cr, .32, -.08, .69, .37, .97, .68);
  cairo_close_path (cr);
  cairo_move_to (cr, .28, .93);
  cairo_line_to (cr, .37, .25);
  cairo_line_to (cr, .82, .58);
  cairo_close_path (cr);
  cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
  cairo_fill (cr);
}

void
_recompute_icon (cairo_t *cr)
{
  cairo_move_to (cr, .65, .1);
  cairo_line_to (cr, .5, .2);
  cairo_line_to (cr, .65, .3);
  cairo_new_sub_path (cr);
  cairo_arc (cr, .5, .5, .35, -80 * std::numbers::pi / 180,
             220 * std::numbers::pi / 180);
  cairo_stroke (cr);
}

void
_accept_icon (cairo_t *cr)
{
  cairo_move_to (cr, .2, .45);
  cairo_line_to (cr, .45, .9);
  cairo_line_to (cr, .9, .2);
  cairo_stroke (cr);
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context c;
  GtkWidget *presets = nullptr, *tuning = nullptr, *area_mode = nullptr;
  std::vector<camera_preset> lamps{};
  std::optional<job<std::vector<camera_preset>>> loading{};
  gtk::wakeup ready{ [this]
                       {
                         if (auto done = take_finished (loading);
                             done && bound && c.find (id))
                           {
                             lamps = done->get ();
                             show_presets ();
                           }
                       } };
  instance_id id;
  const settings reset_values = module_defaults (c, s::name, id);
  GtkWidget *root = _column (), *tabs = gtk_notebook_new (), *source = nullptr,
            *reading = nullptr, *status = nullptr, *hue = nullptr,
            *chroma = nullptr, *row = nullptr, *spot = nullptr,
            *origin = nullptr, *chart_box = nullptr, *report = nullptr,
            *accept = nullptr;
  std::map<std::string, GtkWidget *, std::less<>> fields;
  std::array<GtkWidget *, 3> patches{}, target_controls{};
  std::array<GdkRGBA, 3> colors{};
  gtk::connections links{};
  std::optional<gesture> active{};
  bool bound = true, updating = false, measure = false, mixing = true;
  float sun = 5003, black_body = 5003;
  cmsCIELCh target{};
  std::optional<cmsVEC3> sample{};
  std::optional<valid_edit> camera_edit{};
  std::optional<xy> camera_white{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  std::size_t serial = 0;
  std::shared_ptr<canvas_claim> claim{};
  checker_request request{};
  std::function<void ()> cancel_chart{}, after_frame{};
  bool accepted = false, place_chart = false;
  std::optional<checker_result> result{};
  int corner = -1;
  struct chart_drag
  {
    valid_edit input;
    mask_point anchor;
    std::array<float, 8> start;
  };
  std::optional<chart_drag> moving;
  controls (const panel_context &c, instance_id id) : c (c), id (id) {}

  auto
  get (const auto &key) const
  {
    return c.preferences ? c.preferences->get (key) : key.initial;
  }
  void
  save (const auto &key, auto v)
  {
    if (c.preferences)
      c.preferences->set (key, v);
  }

  void
  finish (bool cancel)
  {
    if (auto token = std::exchange (active, {}))
      c.actions.send (c.editor.id (), end_drag{ *token, cancel });
  }
  void
  unbind ()
  {
    bound = false;
    if (cancel_chart)
      cancel_chart ();
    loading.reset ();
    ++serial;
    pending.reset ();
    claim.reset ();
    links.clear ();
    finish (true);
  }

  void
  commit (const s &p)
  {
    if (!bound || !c.find (id))
      return;
    if (!valid_operation (p)
        || c.actions.send (c.editor.id (), replace_settings{ id, p, active })
               == action_result::rejected)
      {
        if (auto now = c.find<s> (id))
          refresh (*now);
      }
  }

  void
  drag (drag_phase phase, const std::function<void (s &)> &update)
  {
    if (!bound || updating || !c.find (id))
      return;
    if (phase == drag_phase::begin)
      active = c.actions.begin (c.editor.id (), id);
    else if (phase == drag_phase::update && active)
      {
        auto p = present (c.find<s> (id));
        update (p);
        commit (p);
      }
    else
      finish (phase == drag_phase::cancel);
  }

  std::optional<xy>
  camera (const triple *override_neutral = nullptr) const
  {
    if (!override_neutral && camera_edit == c.editor.current ())
      return camera_white;
    if (!c.original)
      return {};
    auto facts = c.original->facts;
    if (override_neutral)
      facts.as_shot_neutral = *override_neutral;
    if (!facts.traits ().color_sensor ()
        || facts.traits ().color != sensor_color::as_shot)
      return {};
    const auto &e = *c.editor.current ();
    const auto raw = std::ranges::find_if (
        e.stack, [] (const instance &i)
          { return i.params.is<rawprepare_settings> (); });
    if (raw == e.stack.end () || e.color.icc)
      return {};
    const auto gains
        = sensor_gains (raw->params.as<rawprepare_settings> (), facts);
    const auto xyz
        = e.color.profile == DT_COLORSPACE_NONE
              ? camera_illuminant ({ .frame = { {}, 1, &facts },
                                     .window = {},
                                     .working = e.working,
                                     .sensor_gains = gains })
              : camera_profile (facts, e.color, {}, e.working, gains)
                    .illuminant;
    return _white (xyz);
  }

  void
  use_preset (s &p, const camera_preset &preset, int tune)
  {
    const auto neutral = preset.at (tune);
    if (const auto white = camera (&neutral))
      {
        p.adaptation = space::cat16;
        p.illuminant = lamp::custom;
        p.x = white->x;
        p.y = white->y;
      }
    else
      {
        gtk_label_set_text (GTK_LABEL (status),
                            _ ("cannot apply this camera preset"));
        gtk_widget_set_visible (status, true);
      }
  }

  void
  choose_preset (int index)
  {
    if (!bound || !c.find (id))
      return;
    if (tuning)
      {
        gtk_box_remove (
            GTK_BOX (gtk_expander_get_child (GTK_EXPANDER (presets))), tuning);
        tuning = nullptr;
      }
    if (index < 0)
      return;
    const auto &preset = lamps[index];
    const int low = preset.neutral.begin ()->first,
              high = preset.neutral.rbegin ()->first;
    const int initial = std::clamp (0, low, high);
    if (low < high)
      {
        tuning = bauhaus::slider (
            _ ("finetune"),
            { double (low), double (high), 1, double (initial), 0 }, initial,
            [weak = weak_from_this (), index] (drag_phase phase, double v)
              {
                if (auto self = weak.lock ())
                  self->drag (phase,
                              [&] (s &p)
                                {
                                  self->use_preset (p, self->lamps[index],
                                                    int (std::round (v)));
                                });
              });
        _append (gtk_expander_get_child (GTK_EXPANDER (presets)), tuning);
      }
    auto p = present (c.find<s> (id));
    use_preset (p, preset, initial);
    commit (p);
  }

  void
  show_presets ()
  {
    auto *box = _column ();
    gtk_expander_set_child (GTK_EXPANDER (presets), box);
    if (lamps.empty ())
      {
        _append (box, gtk_label_new (_ ("no presets for this camera")));
        return;
      }
    std::vector<bauhaus::option> options{ { -1, _ ("user modified") } };
    for (size_t i = 0; i < lamps.size (); ++i)
      options.push_back ({ int (i), _ (lamps[i].name.c_str ()) });
    auto *chooser
        = _append (box, bauhaus::chooser (_ ("settings"), options, -1,
                                          [weak = weak_from_this ()] (int i)
                                            {
                                              if (auto self = weak.lock ())
                                                self->choose_preset (i);
                                            }));
    gtk::attach<field_address> (chooser, id, "camera_preset");
  }

  void
  sync (s &p)
  {
    if (p.illuminant == lamp::manual || p.illuminant == lamp::custom)
      return;
    auto white = light (p);
    if (p.illuminant == lamp::as_shot)
      {
        p.adaptation = space::cat16;
        white = camera ().value_or (xy{ DT_D65_X, DT_D65_Y });
      }
    if (usable_light (white.x, white.y))
      {
        p.x = white.x;
        p.y = white.y;
      }
  }

  void
  set (const std::string &key, field_value value)
  {
    if (!bound || updating)
      return;
    const auto *now = c.find<operation_values> (id);
    if (!now)
      return;
    auto changed = *now;
    changed.fields.at (key) = value;
    if (!valid_operation (changed))
      {
        refresh (now->as<s> ());
        return;
      }
    auto p = changed.as<s> ();
    if (key == "illuminant")
      {
        auto old = now->as<s> ();
        if (old.illuminant == lamp::as_shot)
          {
            sync (old);
            p.x = old.x;
            p.y = old.y;
          }
        if (p.illuminant == lamp::daylight)
          p.temperature = sun;
        if (p.illuminant == lamp::black_body)
          p.temperature = black_body;
      }
    if (key == "illuminant" || key == "temperature" || key == "tint"
        || key == "fluorescent" || key == "led")
      sync (p);
    commit (p);
  }

  int
  choice (std::string_view key, int value) const
  {
    if (key == "illuminant")
      {
        const auto root = c.editor.current ();
        if (value == int (lamp::custom) && !root->input.color_sensor ())
          return int (lamp::manual);
        if (value == int (lamp::as_shot)
            && (!root->input.color_sensor ()
                || root->input.color != sensor_color::as_shot
                || monochrome_sensor (root)))
          return int (lamp::pipeline);
      }
    return value;
  }

  GtkWidget *
  field (GtkWidget *box, const std::string &key)
  {
    const auto &spec = slider_spec (s::name, key);
    const auto &values = present (c.find<operation_values> (id));
    GtkWidget *w;
    if (!spec.choices.empty ())
      {
        std::vector<bauhaus::option> options;
        for (int i = 0; i < int (spec.choices.size ()); ++i)
          if (choice (key, i) == i)
            options.push_back ({ i, _ (spec.choices[i]) });
        w = bauhaus::chooser (
            _ (spec.label), options, choice (key, values.get<int> (key)),
            [weak = weak_from_this (), key] (int v)
              {
                if (auto self = weak.lock ())
                  self->set (key, v);
              },
            choice (key, reset_values.get<int> (key)));
      }
    else if (std::holds_alternative<bool> (spec.initial))
      {
        w = gtk_check_button_new ();
        auto *label = gtk_label_new (_ (spec.label));
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
        gtk_check_button_set_child (GTK_CHECK_BUTTON (w), label);
        gtk_widget_set_tooltip_text (w, _ (spec.label));
        links.push_back (gtk::connect (
            w, "toggled", [this, key] (GtkCheckButton *b)
              { set (key, bool (gtk_check_button_get_active (b))); }));
        bind_input (w, { .double_click =
                             [weak = weak_from_this (), key] (pointer_sample)
                           {
                             if (auto self = weak.lock ())
                               self->set (key,
                                          self->reset_values.fields.at (key));
                           },
                         .capture = true });
      }
    else
      {
        auto limits = field_limits (spec);
        limits.zoom_step = get (zoom_step);
        limits.reset = display_value (spec, reset_values.get (key));
        w = bauhaus::slider (
            _ (spec.label), limits, values.get (key),
            [weak = weak_from_this (), key] (drag_phase phase, double v)
              {
                if (auto self = weak.lock ();
                    self && self->bound && self->c.find (self->id))
                  {
                    if (phase == drag_phase::begin)
                      self->active = self->c.actions.begin (
                          self->c.editor.id (), self->id);
                    else if (phase == drag_phase::update && self->active)
                      self->set (key, float (v));
                    else
                      self->finish (phase == drag_phase::cancel);
                  }
              });
      }
    gtk::attach<field_address> (w, id, key);
    fields.emplace (key, w);
    return _append (box, w);
  }

  GtkWidget *
  paint (int index, const char *label)
  {
    return patches[index] = drawing_area (
               label, 42, 18,
               [weak = weak_from_this (), index] (const paint_context &ctx)
                 {
                   if (auto self = weak.lock ())
                     {
                       const auto &v = self->colors[index];
                       cairo_set_source_rgb (ctx.cr, v.red, v.green, v.blue);
                       cairo_rectangle (ctx.cr, 1, 1, ctx.width - 2,
                                        ctx.height - 2);
                       cairo_fill (ctx.cr);
                     }
                 });
  }

  void
  spot_display ()
  {
    target.L = std::clamp (target.L, 0., 100.);
    target.C = std::clamp (target.C, 0., 128.);
    target.h = std::clamp (target.h, 0., 360.);
    bauhaus::set_value (target_controls[0], target.L);
    bauhaus::set_value (target_controls[1], target.h);
    bauhaus::set_value (target_controls[2], target.C);
    colors[2] = _swatch (_xyz (target));
    gtk_widget_queue_draw (patches[2]);
    save (_l, target.L);
    save (_h, target.h);
    save (_c, target.C);
  }

  void
  apply ()
  {
    auto p = bound ? c.find<s> (id) : std::nullopt;
    if (!p || !sample)
      return;
    const auto &working = working_profile (c.editor.current ()->working);
    if (p->illuminant == lamp::as_shot)
      sync (*p);
    const auto t = prepare (*p, working);
    if (measure)
      {
        target = _lch (balanced (t, *sample, mixing));
        spot_display ();
        return;
      }
    try
      {
        const auto white = match_light (t, *sample, _xyz (target), mixing);
        p->illuminant = lamp::manual;
        p->x = white.x;
        p->y = white.y;
        commit (*p);
      }
    catch (const std::invalid_argument &)
      {
        gtk_label_set_text (
            GTK_LABEL (status),
            _ ("cannot determine the illuminant from this sample"));
      }
  }

  void
  pick (GtkWidget *button)
  {
    if (!bound || !c.find (id) || !c.pick_area)
      return;
    c.arm (
        { button, id, measurement_space::working }, pending,
        [this] (const picked_colors &reading)
          {
            const auto &v = reading.input;
            sample = applied (
                matrix_of (
                    working_profile (c.editor.current ()->working).to_xyz),
                { { v.mean[0], v.mean[1], v.mean[2] } });
            const auto lch = _lch (*sample);
            gtk_label_set_text (
                GTK_LABEL (origin),
                std::format ("L: {:.1f}%\nh: {:.1f}°\nc: {:.1f}", lch.L, lch.h,
                             lch.C)
                    .c_str ());
            colors[1] = _swatch (*sample);
            gtk_widget_queue_draw (patches[1]);
            apply ();
          });
  }

  void
  mapping (GtkWidget *box)
  {
    spot = _append (box, _expander (_ ("area color mapping")));
    auto *contents = _column ();
    gtk_expander_set_child (GTK_EXPANDER (spot), contents);
    gtk_expander_set_expanded (GTK_EXPANDER (spot), get (_expanded));
    links.push_back (gtk::connect (
        spot, "notify::expanded",
        [this]
          {
            save (_expanded,
                  bool (gtk_expander_get_expanded (GTK_EXPANDER (spot))));
          }));
    area_mode = _append (
        contents, bauhaus::chooser (
                      _ ("area mode"),
                      { { 0, _ ("correction") }, { 1, _ ("measure") } }, 0,
                      [weak = weak_from_this ()] (int i)
                        {
                          if (auto self = weak.lock (); self && self->bound)
                            self->measure = i;
                        }));
    mixing = get (_mix);
    auto *toggle = _append (contents, gtk_check_button_new ());
    auto *label = gtk_label_new (_ (_mix.label));
    gtk_label_set_wrap (GTK_LABEL (label), true);
    gtk_check_button_set_child (GTK_CHECK_BUTTON (toggle), label);
    gtk_check_button_set_active (GTK_CHECK_BUTTON (toggle), mixing);
    links.push_back (gtk::connect (toggle, "toggled",
                                   [this] (GtkCheckButton *b)
                                     {
                                       mixing
                                           = gtk_check_button_get_active (b);
                                       save (_mix, mixing);
                                       apply ();
                                     }));
    auto *line
        = _append (contents, gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
    auto *in = _append (line, _column ()), *out = _append (line, _column ());
    _append (in, gtk_label_new (_ ("input")));
    _append (in, paint (1, _ ("input color")));
    origin = _append (in, gtk_label_new (_ ("L: N/A\nh: N/A\nc: N/A")));
    _append (out, gtk_label_new (_ ("target")));
    _append (out, paint (2, _ ("target color")));
    gtk_widget_set_hexpand (out, true);
    target = { get (_l), get (_c), get (_h) };
    int k = 0;
    for (auto *key : { &_l, &_h, &_c })
      {
        auto *slider = bauhaus::slider (
            _ (key->label), { 0, key->maximum, 0, key->initial, 1 },
            get (*key),
            [weak = weak_from_this (), k] (drag_phase phase, double v)
              {
                auto self = weak.lock ();
                if (!self || !self->bound)
                  return;
                if (phase == drag_phase::begin && self->sample
                    && !self->measure)
                  self->active
                      = self->c.actions.begin (self->c.editor.id (), self->id);
                if (phase == drag_phase::update || phase == drag_phase::cancel)
                  {
                    (k == 0   ? self->target.L
                     : k == 1 ? self->target.h
                              : self->target.C) = v;
                    self->spot_display ();
                    if (!self->measure && phase == drag_phase::update)
                      self->apply ();
                  }
                if (phase == drag_phase::end || phase == drag_phase::cancel)
                  self->finish (phase == drag_phase::cancel);
              });
        target_controls[k++] = _append (out, slider);
      }
    bauhaus::set_hue_gradient (target_controls[1]);
    spot_display ();
  }

  void
  invalidate ()
  {
    after_frame = {};
    if (auto cancel = std::exchange (cancel_chart, {}))
      cancel ();
    ++serial;
    result.reset ();
    gtk_widget_set_sensitive (accept, false);
    gtk_label_set_text (GTK_LABEL (report), "");
    if (claim)
      claim->redraw ();
  }

  void
  solve (bool validate)
  {
    if (!bound || !c.find (id))
      return;
    invalidate ();
    auto &host = *gtk::attached<checker_host> (root);
    if (!host.request)
      {
        gtk_label_set_text (GTK_LABEL (report),
                            _ ("the chart needs a preview reading"));
        return;
      }
    auto p = present (c.find<s> (id));
    if (!std::ranges::equal (p.checker_box, request.corners,
                             [] (float a, float b)
                               { return std::abs (a - b) < 1e-6f; }))
      {
        p.checker_box = request.corners;
        if (c.actions.send (c.editor.id (), replace_settings{ id, p })
                == action_result::rejected
            || !bound)
          return;
      }
    request.validate = validate;
    host.request (
        request,
        [weak = weak_from_this (), number = serial,
         edit = c.editor.current ()] (checker_reading reading)
          {
            const auto self = weak.lock ();
            if (!self || !self->bound || self->serial != number
                || self->c.editor.current () != edit
                || self->request != reading.request
                || reading.working != edit->working)
              return;
            const auto params = self->c.find<s> (self->id);
            if (!params)
              return;
            try
              {
                self->result = solve_checker (reading, *params);
                _report (GTK_LABEL (self->report), *self->result, *edit,
                         self->id, self->c.facts);
                gtk_widget_set_sensitive (self->accept,
                                          bool (self->result->profile));
                if (self->claim)
                  self->claim->redraw ();
              }
            catch (const std::invalid_argument &)
              {
                gtk_label_set_text (GTK_LABEL (self->report),
                                    _ ("cannot calibrate this chart"));
              }
          });
  }

  void
  overlay (GtkSnapshot *snapshot, const canvas_frame &frame)
  {
    const auto view = frame.project (id);
    if (!view || !bound || !c.find (id))
      return;
    const auto &bounds = view->bounds;
    const auto screen = [&] (xy p)
      {
        return frame.map.forward (view->forward (point_in<dt::space::input>{
            bounds.x - .5 + p.x * bounds.width,
            bounds.y - .5 + p.y * bounds.height }));
      };
    const auto &b = frame.map.bounds;
    const auto pos = frame.map.forward ({ b.x - .5, b.y - .5 });
    const auto rect = GRAPHENE_RECT_INIT (float (pos.x), float (pos.y),
                                          float (b.width * frame.map.scale),
                                          float (b.height * frame.map.scale));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &rect);
    const auto &q = request.corners;
    const auto model = projection (q);
    const auto &target = chart (request.chart);
    const float rx
        = target.radius * std::hypot (1.f, target.aspect) * request.scale,
        ry = rx / target.aspect;
    const auto segment = [&] (pixel_point a, pixel_point b)
      {
        cairo_move_to (cr, a.x, a.y);
        cairo_line_to (cr, b.x, b.y);
      };
    const auto chart_point
        = [&] (xy p) { return screen (project (model, p)); };
    for (int i = 0; i < 8; i += 2)
      {
        const auto p = screen ({ q[i], q[i + 1] });
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_set_line_width (cr, 2);
        if (corner == i)
          for (int sign : { -1, 1 })
            {
              segment ({ p.x + 9 * sign, p.y }, { p.x + 18 * sign, p.y });
              segment ({ p.x, p.y + 9 * sign }, { p.x, p.y + 18 * sign });
            }
        cairo_new_sub_path (cr);
        cairo_arc (cr, p.x, p.y, 8, 0, 2 * G_PI);
        cairo_stroke (cr);
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_arc (cr, p.x, p.y, 1.5, 0, 2 * G_PI);
        cairo_fill (cr);
      }
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_set_line_width (cr, 1.5);
    segment (chart_point ({ 0, .5 }), chart_point ({ 1, .5 }));
    segment (chart_point ({ .5, 0 }), chart_point ({ .5, 1 }));
    cairo_stroke (cr);
    for (size_t k = 0; k < target.patches.size (); ++k)
      {
        const auto &patch = target.patches[k];
        const auto [u, v] = patch.center;
        const auto a = chart_point ({ u - rx, v - ry }),
                   b = chart_point ({ u + rx, v - ry }),
                   d = chart_point ({ u - rx, v + ry }),
                   e = chart_point ({ u + rx, v + ry });
        segment (a, b);
        cairo_line_to (cr, e.x, e.y);
        cairo_line_to (cr, d.x, d.y);
        cairo_close_path (cr);
        if (result && result->errors[k] > 2.3f)
          segment (a, e);
        if (result && result->errors[k] > 4.6f)
          segment (b, d);
        cairo_set_line_cap (cr, CAIRO_LINE_CAP_SQUARE);
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_set_line_width (cr, 5);
        cairo_stroke_preserve (cr);
        cairo_set_line_width (cr, 2);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_stroke (cr);
        cmsCIEXYZ xyz;
        cmsLab2XYZ (nullptr, &xyz, &patch.reference);
        const auto color = _swatch ({ { xyz.X, xyz.Y, xyz.Z } });
        gdk_cairo_set_source_rgba (cr, &color);
        const auto center = chart_point (patch.center);
        // the local area scale includes downstream warps as well as the chart
        constexpr float h = .001f;
        const auto left = chart_point ({ u - h, v }),
                   right = chart_point ({ u + h, v }),
                   top = chart_point ({ u, v - h }),
                   bottom = chart_point ({ u, v + h });
        const auto scale
            = std::sqrt (std::abs ((right.x - left.x) * (bottom.y - top.y)
                                   - (right.y - left.y) * (bottom.x - top.x)))
              / (2 * h);
        cairo_arc (cr, center.x, center.y, .25 * (rx + ry) * scale, 0,
                   2 * G_PI);
        cairo_fill (cr);
      }
    cairo_destroy (cr);
  }

  int
  nearest (pointer_sample at, const canvas_frame &frame,
           const edit_projection &view) const
  {
    const auto p = frame.map.reverse ({ at.x, at.y });
    double best = 15;
    int found = -1;
    const auto &q = request.corners;
    for (int i = 0; i < 8; i += 2)
      {
        const auto pt = view.forward (mask_point{ q[i], q[i + 1] });
        if (const double distance = std::hypot (p.x - pt.x, p.y - pt.y);
            distance < best)
          {
            found = i;
            best = distance;
          }
      }
    return found;
  }

  void
  cancel_move ()
  {
    request.corners = moving->start;
    moving.reset ();
  }

  bool
  move (drag_phase phase, pointer_sample at, const canvas_frame &frame)
  {
    if (!bound)
      return false;
    const auto view = frame.project (id);
    if (phase == drag_phase::cancel || !view
        || !same_control_input (frame, c.editor, id))
      {
        if (moving)
          {
            cancel_move ();
            invalidate ();
          }
        return phase != drag_phase::begin;
      }
    auto &q = request.corners;
    const auto p = view->normalize (frame.map.reverse ({ at.x, at.y }));
    if (phase == drag_phase::begin)
      {
        corner = nearest (at, frame, *view);
        if (corner < 0)
          return false;
        moving.emplace (c.editor.accepted (), p, q);
        return true;
      }
    if (moving)
      {
        const auto &[input, anchor, start] = *moving;
        auto next = start;
        next[corner] = std::clamp (start[corner] + (p.x - anchor.x), 0.f, 1.f);
        next[corner + 1]
            = std::clamp (start[corner + 1] + (p.y - anchor.y), 0.f, 1.f);
        if (convex (next))
          q = next;
        if (phase == drag_phase::end)
          moving.reset ();
        invalidate ();
      }
    return true;
  }

  void
  fit_chart ()
  {
    if (!place_chart || !claim)
      return;
    if (const auto box = claim->corners (id, 10))
      {
        auto q = request.corners;
        for (int i = 0; i < 4; ++i)
          {
            q[2 * i] = std::clamp ((*box)[i].x, 0.f, 1.f);
            q[2 * i + 1] = std::clamp ((*box)[i].y, 0.f, 1.f);
          }
        if (convex (q))
          request.corners = q;
        place_chart = false;
      }
  }

  void
  begin_chart ()
  {
    invalidate ();
    moving.reset ();
    corner = -1;
    claim.reset ();
    if (!gtk_expander_get_expanded (GTK_EXPANDER (chart_box)))
      return;
    auto p = c.find<s> (id);
    if (!p)
      return;
    place_chart = !convex (p->checker_box);
    request.corners = place_chart ? checker_request{}.corners : p->checker_box;
    if (!c.find (id)->enabled
        && (c.actions.send (c.editor.id (), set_enabled{ id, true })
                == action_result::rejected
            || !bound))
      return;
    if (!c.take_canvas)
      return;
    auto weak = weak_from_this ();
    claim = c.take_canvas (
        { .drag =
              [weak] (drag_phase phase, pointer_sample at,
                      const canvas_frame &frame)
            {
              auto self = weak.lock ();
              return self && self->move (phase, at, frame);
            },
          .hover =
              [weak] (std::optional<pointer_sample> at,
                      const canvas_frame &frame)
            {
              if (auto self = weak.lock (); self && self->bound)
                {
                  const auto view = frame.project (self->id);
                  const int hit
                      = at && view ? self->nearest (*at, frame, *view) : -1;
                  if (std::exchange (self->corner, hit) != hit)
                    {
                      self->claim->set_cursor (hit >= 0 ? "none" : nullptr);
                      self->claim->redraw ();
                    }
                }
            },
          .overlay =
              [weak] (GtkSnapshot *snapshot, const canvas_frame &frame)
            {
              if (auto self = weak.lock ())
                self->overlay (snapshot, frame);
            },
          .ended =
              [weak]
            {
              if (auto self = weak.lock (); self && self->bound)
                gtk_expander_set_expanded (GTK_EXPANDER (self->chart_box),
                                           false);
            },
          .double_click =
              [weak]
            {
              if (auto self = weak.lock (); self && self->bound)
                {
                  self->place_chart = true;
                  self->fit_chart ();
                  self->invalidate ();
                }
            } });
    fit_chart ();
  }

  void
  checker ()
  {
    auto &host = gtk::attach<checker_host> (root);
    if (c.analyze)
      host.request = [weak = weak_from_this ()] (
                         const checker_request &chart,
                         std::function<void (checker_reading)> receive)
        {
          if (auto self = weak.lock (); self && self->bound)
            {
              if (self->cancel_chart)
                self->cancel_chart ();
              // storing a new box schedules a frame for that edit
              auto start = [weak, chart, receive = std::move (receive)]
                {
                  if (const auto panel = weak.lock ())
                    panel->cancel_chart = panel->c.analyze (
                        panel->id, measurement_grid::preview,
                        checker_analysis (chart),
                        [receive] (const typed_settings *result)
                          {
                            if (result)
                              receive (result->as<checker_reading> ());
                          });
                };
              if (self->accepted)
                start ();
              else
                self->after_frame = std::move (start);
            }
        };
    host.illuminant = [weak = weak_from_this ()] (std::optional<triple> white)
      {
        if (auto self = weak.lock (); self && self->bound)
          if (auto p = self->c.find<s> (self->id))
            {
              self->camera_edit = self->c.editor.current ();
              self->camera_white = _white (white);
              if (p->illuminant == lamp::as_shot)
                self->show_light (*p);
            }
      };
    host.invalidate = [weak = weak_from_this ()]
      {
        if (auto self = weak.lock (); self && self->bound)
          {
            self->invalidate ();
            self->camera_edit.reset ();
            if (auto p = self->c.find<s> (self->id);
                p && p->illuminant == lamp::as_shot)
              self->show_light (*p);
          }
      };
    chart_box
        = _append (root, _expander (_ ("calibrate with a color checker")));
    auto *box = _column ();
    gtk_expander_set_child (GTK_EXPANDER (chart_box), box);
    gtk_widget_set_tooltip_text (
        chart_box,
        _ ("use a color checker target to autoset CAT and channels"));
    request.chart = get (_chart);
    request.strategy = get (_strategy);
    request.scale = get (_scale);
    auto *chart_type = _append (
        box, bauhaus::chooser (
                 _ (_chart.label),
                 { { 0, _ ("Xrite ColorChecker 24 pre-2014") },
                   { 1, _ ("Xrite/Calibrite ColorChecker 24 post-2014") },
                   { 2, _ ("Datacolor SpyderCheckr 24") },
                   { 3, _ ("Datacolor SpyderCheckr 48") },
                   { 4, _ ("Datacolor SpyderCheckr Photo") } },
                 request.chart,
                 [weak = weak_from_this ()] (int v)
                   {
                     if (auto self = weak.lock (); self && self->bound)
                       {
                         self->request.chart = v;
                         self->save (_chart, v);
                         self->invalidate ();
                       }
                   }));
    gtk_widget_set_tooltip_text (
        chart_type, _ ("choose the vendor and the type of your chart"));
    auto *strategy
        = _append (box, bauhaus::chooser (_ (_strategy.label),
                                          { { 0, _ ("none") },
                                            { 1, _ ("neutral colors") },
                                            { 2, _ ("saturated colors") },
                                            { 3, _ ("skin and soil colors") },
                                            { 4, _ ("foliage colors") },
                                            { 5, _ ("sky and water colors") },
                                            { 6, _ ("average delta E") },
                                            { 7, _ ("maximum delta E") } },
                                          request.strategy,
                                          [weak = weak_from_this ()] (int v)
                                            {
                                              if (auto self = weak.lock ();
                                                  self && self->bound)
                                                {
                                                  self->request.strategy = v;
                                                  self->save (_strategy, v);
                                                  self->invalidate ();
                                                }
                                            }));
    gtk_widget_set_tooltip_text (
        strategy,
        _ ("choose the colors that will be optimized with higher priority\n"
           "neutral colors give the lowest average delta E but a high maximum "
           "delta E\n"
           "saturated colors give the lowest maximum delta E but a high "
           "average delta E\n"
           "none is a trade-off between both\n"
           "the others protect specific hues"));
    auto *scale = _append (
        box, bauhaus::slider (
                 _ (_scale.label), { 0, 1, 0, .5, 3 }, request.scale,
                 [weak = weak_from_this ()] (drag_phase phase, double v)
                   {
                     if (auto self = weak.lock ();
                         self && self->bound
                         && (phase == drag_phase::update
                             || phase == drag_phase::cancel))
                       {
                         self->request.scale = v;
                         self->save (_scale, v);
                         self->invalidate ();
                       }
                   }));
    gtk_widget_set_tooltip_text (
        scale, _ ("reduce the radius to sample the center of each patch\n"
                  "useful when perspective correction is imprecise or the "
                  "frame casts shadows on the patch edges"));
    report = _append (box, gtk_label_new (""));
    gtk_widget_set_tooltip_text (
        report, _ ("the delta E is using the CIE 2000 formula"));
    gtk_label_set_wrap (GTK_LABEL (report), true);
    gtk_label_set_xalign (GTK_LABEL (report), 0);
    auto *buttons = _append (box, gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
    gtk_widget_set_halign (buttons, GTK_ALIGN_END);
    gtk_widget_set_margin_end (buttons, 16);
    auto button = [&] (const char *label, const char *tip,
                       void (*icon) (cairo_t *), auto action)
      {
        auto *b = _append (
            buttons, icon_button (label,
                                  [icon] (const paint_context &paint)
                                    {
                                      cairo_scale (paint.cr, paint.width,
                                                   paint.height);
                                      cairo_set_line_width (paint.cr, .075);
                                      icon (paint.cr);
                                    }));
        gtk_widget_set_tooltip_text (b, tip);
        links.push_back (gtk::connect (b, "clicked", action));
        return b;
      };
    button (_ ("validate"), _ ("check the output delta E"), _validate_icon,
            [this] { solve (true); });
    button (_ ("recompute"), _ ("recompute the profile"), _recompute_icon,
            [this] { solve (false); });
    accept
        = button (_ ("accept"),
                  _ ("accept the computed profile and set it in the module"),
                  _accept_icon,
                  [this]
                    {
                      if (result && result->profile)
                        {
                          auto p = *result->profile;
                          commit (p);
                        }
                    });
    links.push_back (gtk::connect (chart_box, "notify::expanded",
                                   [this] { begin_chart (); }));
  }

  void
  reset ()
  {
    gtk_expander_set_expanded (GTK_EXPANDER (chart_box), false);
    measure = false;
    bauhaus::set_choice (area_mode, 0);
    sample.reset ();
    gtk_label_set_text (GTK_LABEL (origin), _ ("L: N/A\nh: N/A\nc: N/A"));
    sun = black_body = 5003;
  }

  void
  gradients (const s &p)
  {
    const auto t = prepare (p, working_profile (c.editor.current ()->working));
    const auto display = product (
        matrix_of (working_profile (DT_COLORSPACE_LIN_REC709).from_xyz),
        t.to_xyz);
    int output = 0;
    for (const std::string name : { "red", "green", "blue" })
      {
        const auto &a = t.mix.v[output].n;
        int input = 0;
        for (const auto *suffix : { "_r", "_g", "_b" })
          {
            const double other = a[(input + 1) % 3] + a[(input + 2) % 3];
            std::vector<bauhaus::stop> stops;
            for (int i = 0; i <= 16; ++i)
              {
                const double pos = i / 16.;
                cmsVEC3 cone{ { .5, .5, .5 } };
                cone.n[output] = .5 * (4 * pos - 2 + other);
                const auto rgb = applied (display, cone);
                const auto peak
                    = std::max ({ 1e-6, rgb.n[0], rgb.n[1], rgb.n[2] });
                const auto level = [&] (int j)
                  { return float (std::max (0., rgb.n[j]) / peak); };
                stops.push_back (
                    { pos, { level (0), level (1), level (2), 1 } });
              }
            bauhaus::set_gradient (fields.at (name + suffix), stops);
            ++input;
          }
        ++output;
      }
  }

  void
  refresh (const s &p)
  {
    if (!bound)
      return;
    updating = true;
    pending.reset ();
    if (moving
        && !same_control_input (moving->input, c.editor.current (),
                                present (c.find (id))))
      cancel_move ();
    invalidate ();
    const operation_values values = p;
    for (auto &[key, w] : fields)
      {
        const auto &v = values.fields.at (key);
        if (auto *flag = std::get_if<bool> (&v))
          gtk_check_button_set_active (GTK_CHECK_BUTTON (w), *flag);
        else if (auto *i = std::get_if<int> (&v))
          bauhaus::set_choice (w, choice (key, *i));
        else
          bauhaus::set_value (w, std::get<float> (v));
      }
    gradients (p);
    const auto mode = p.illuminant;
    if (mode == lamp::daylight)
      sun = p.temperature;
    else if (mode == lamp::black_body)
      black_body = p.temperature;
    const bool cat = p.adaptation != space::rgb,
               manual = cat && (mode == lamp::custom || mode == lamp::manual);
    const bool thermal
        = cat && (mode == lamp::daylight || mode == lamp::black_body);
    gtk_widget_set_visible (source, cat);
    if (presets)
      gtk_widget_set_visible (presets, cat);
    gtk_widget_set_visible (row, cat);
    gtk_widget_set_sensitive (fields.at ("adaptation"), mode != lamp::as_shot);
    gtk_widget_set_visible (fields.at ("temperature"), thermal);
    gtk_widget_set_visible (fields.at ("tint"), thermal);
    gtk_widget_set_visible (fields.at ("fluorescent"),
                            cat && mode == lamp::fluorescent);
    gtk_widget_set_visible (fields.at ("led"), cat && mode == lamp::led);
    gtk_widget_set_visible (fields.at ("version"), p.version != 2);
    gtk_widget_set_visible (hue, manual);
    gtk_widget_set_visible (chroma, manual);
    show_light (p);
    updating = false;
  }

  void
  show_light (const s &p)
  {
    const auto white = p.illuminant == lamp::as_shot
                           ? camera ()
                           : std::optional{ light (p) };
    const auto w = white.value_or (xy{ DT_D65_X, DT_D65_Y });
    auto [h, r] = coordinates (w);
    if (r > .001)
      bauhaus::set_value (hue, std::round (h * 10) / 10);
    else
      h = gtk_spin_button_get_value (bauhaus::entry (hue));
    bauhaus::set_value (chroma, std::round (r * 10) / 10);
    const auto [t, model] = correlated_temperature (w);
    const auto text
        = t && white ? std::format ("CCT: {:.0f} K ({})", t, _model (model))
                     : _ ("CCT: undefined");
    gtk_label_set_text (GTK_LABEL (reading), text.c_str ());
    colors[0] = _color (w);
    gtk_widget_queue_draw (patches[0]);
    bauhaus::set_gradient (
        chroma,
        { { 0, { 1, 1, 1, 1 } }, { 1, _color (chromaticity ({ h, 100 })) } });
    const auto *item = c.find (id);
    const char *warning
        = !white ? _ ("the recorded illuminant is unavailable")
          : item && module_warning (c, *item)
              ? _ ("more than one instance is adapting the scene illuminant")
          : p.normalize_gray && p.gray != triple{}
                  && p.gray[0] + p.gray[1] + p.gray[2] == 0
              ? _ ("gray channels sum to zero, normalization disabled")
              : "";
    gtk_label_set_text (GTK_LABEL (status), warning);
    gtk_widget_set_visible (status, *warning != '\0');
  }

  GtkWidget *
  polar_slider (GtkWidget *box, bool angle)
  {
    const auto d = coordinates ({ .333f, .333f });
    auto *control = bauhaus::slider (
        angle ? _ ("hue") : _ ("chroma"),
        { 0, angle ? 360. : 300., 0, angle ? d.hue : d.chroma, 1, 0,
          angle ? 360. : 100., angle ? "°" : "%" },
        0,
        [weak = weak_from_this (), angle] (drag_phase phase, double value)
          {
            if (auto self = weak.lock ())
              self->drag (phase,
                          [&] (s &p)
                            {
                              const float h
                                  = angle ? value
                                          : gtk_spin_button_get_value (
                                                bauhaus::entry (self->hue)),
                                  r = angle
                                          ? gtk_spin_button_get_value (
                                                bauhaus::entry (self->chroma))
                                          : value;
                              const auto w = chromaticity ({ h, r });
                              p.x = w.x;
                              p.y = w.y;
                            });
          });
    gtk::attach<field_address> (control, id, angle ? "hue" : "chroma");
    return _append (box, control);
  }

  std::vector<tab_fields>
  build ()
  {
    std::vector<tab_fields> pages;
    status = _append (root, gtk_label_new (""));
    gtk_label_set_wrap (GTK_LABEL (status), true);
    _append (root, tabs);
    gtk_widget_add_css_class (tabs, "operation-tabs");
    gtk_notebook_set_show_border (GTK_NOTEBOOK (tabs), false);
    auto page = [&] (const char *label, const char *tip)
      {
        pages.emplace_back ();
        auto *box = _column ();
        auto *title = gtk_label_new (label);
        gtk_widget_set_margin_start (title, 1);
        gtk_widget_set_margin_end (title, 1);
        gtk_widget_set_tooltip_text (title, tip);
        gtk_notebook_append_page (GTK_NOTEBOOK (tabs), box, title);
        if (g_utf8_strlen (label, -1) > 4)
          {
            gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
            auto *tab = gtk_notebook_get_page (GTK_NOTEBOOK (tabs), box);
            g_object_set (tab, "tab-expand", true, nullptr);
          }
        return box;
      };
    auto *cat = page (_ ("CAT"), _ ("chromatic adaptation transform"));
    field (cat, "adaptation");
    row = _append (cat, gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
    reading = _append (row, gtk_label_new (""));
    gtk_label_set_wrap (GTK_LABEL (reading), true);
    gtk_widget_set_hexpand (_append (row, paint (0, _ ("scene illuminant"))),
                            true);
    auto *button
        = _append (row, bauhaus::picker_button (
                            _ ("set white balance to detected from area")));
    gtk_widget_set_sensitive (button, bool (c.pick_area));
    gtk::attach<field_address> (button, id, "picker");
    links.push_back (
        gtk::connect (button, "clicked", [this, button] { pick (button); }));
    source = field (cat, "illuminant");
    if (c.workers && c.original && c.original->facts.xyz_to_camera
        && !c.original->facts.fourth
        && !monochrome_sensor (c.editor.current ()))
      {
        presets = _append (cat, _expander (_ ("camera presets")));
        gtk::attach<field_address> (presets, id, "camera_presets");
        links.push_back (gtk::connect (
            presets, "notify::expanded",
            [this]
              {
                if (!gtk_expander_get_expanded (GTK_EXPANDER (presets))
                    || loading
                    || gtk_expander_get_child (GTK_EXPANDER (presets)))
                  return;
                loading = c.workers->submit (
                    [make = c.original->facts.make,
                     model = c.original->facts.model] (std::stop_token)
                      { return camera_presets (make, model); },
                    ready.remote ());
              }));
      }
    field (cat, "fluorescent");
    field (cat, "led");
    auto *temperature = field (cat, "temperature");
    field (cat, "tint");
    hue = polar_slider (cat, true);
    chroma = polar_slider (cat, false);
    std::vector<bauhaus::stop> hues, temps;
    for (int i = 0; i <= 32; ++i)
      {
        const float f = i / 32.f;
        hues.push_back ({ f, _color (chromaticity ({ 360 * f, 50 })) });
        temps.push_back (
            { f, _color (light (s{ .temperature = 3000 + 4000 * f })) });
      }
    bauhaus::set_gradient (hue, hues);
    bauhaus::set_gradient (temperature, temps);
    field (cat, "gamut");
    field (cat, "clip");
    for (auto key : { "adaptation", "illuminant", "fluorescent", "led",
                      "temperature", "gamut", "clip" })
      pages.back ().add (fields.at (key));
    // hue and chroma edit the white point without separate saved fields
    pages.back ().controls.push_back ({ "x", hue, false });
    pages.back ().controls.push_back ({ "y", chroma, false });
    pages.back ().controls.push_back ({ "tint", fields.at ("tint"), false });
    mapping (cat);
    const std::array titles
        = { _ ("R"),          _ ("G"),   _ ("B"), _ ("colorfulness"),
            _ ("brightness"), _ ("gray") };
    const std::array tips
        = { _ ("output R"),          _ ("output G"),
            _ ("output B"),          _ ("output colorfulness"),
            _ ("output brightness"), _ ("output gray") };
    int i = 0;
    for (const std::string name :
         { "red", "green", "blue", "saturation", "lightness", "gray" })
      {
        auto *box = page (titles[i], tips[i]);
        ++i;
        for (auto suffix : { "_r", "_g", "_b" })
          pages.back ().add (field (box, name + suffix));
        pages.back ().add (field (box, "normalize_" + name));
        if (name == "saturation")
          pages.back ().add (field (box, "version"));
      }
    gtk_notebook_set_current_page (GTK_NOTEBOOK (tabs), get (_page));
    links.push_back (gtk::connect (tabs, "switch-page",
                                   [this] (GtkNotebook *, GtkWidget *, guint n)
                                     { save (_page, int (n)); }));
    checker ();
    refresh (present (c.find<s> (id)));
    return pages;
  }
};
}

panel_content
channelmixerrgb_panel (const panel_context &c, instance_id id)
{
  auto self = std::make_shared<controls> (c, id);
  auto pages = self->build ();
  panel_content panel{
    self->root, [self] { self->unbind (); }, [self] (const instance &i)
      { self->refresh (i.params.as<channelmixerrgb_settings> ()); },
    self->fields.at ("adaptation"), [self] { self->reset (); }
  };
  panel.preview = [self] (const view_frame *frame)
    {
      self->accepted = bool (frame);
      if (frame)
        {
          self->fit_chart ();
          if (auto start = std::exchange (self->after_frame, {}))
            start ();
        }
    };
  panel.reading = [self] (const typed_settings *result)
    {
      auto &host = *gtk::attached<calibration::checker_host> (self->root);
      if (result)
        host.illuminant (result->as<std::optional<calibration::triple>> ());
      else
        host.invalidate ();
    };
  bind_tabs (panel, c, id, GTK_NOTEBOOK (self->tabs),
             { .elements = channelmixerrgb_actions () }, std::move (pages));
  return panel;
}
}
