/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_colorbalance_sample_cpu.h"
#include "ops/colorbalance/settings.h"
#include "runtime/analysis.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
using settings = colorbalance_settings;
using rgb = std::array<float, 3>;

constexpr std::array grades{ &settings::lift, &settings::gamma,
                             &settings::gain };
constexpr std::array sections{ N_ ("shadows: lift / offset"),
                               N_ ("mid-tones: gamma / power"),
                               N_ ("highlights: gain / slope") };
constexpr std::array cdl_labels{ N_ ("offset"), N_ ("power"), N_ ("slope") };
constexpr std::array lgg_labels{ N_ ("lift"), N_ ("gamma"), N_ ("gain") };

struct patch
{
  rgb color;
  float luma;
};

std::optional<patch>
_prophoto (const rgb &lab)
{
  float sample[4];
  Halide::Runtime::Buffer<float, 1> buffer (sample, 4);
  if (dt_hl_colorbalance_sample_cpu (lab[0], lab[1], lab[2], buffer))
    return {};
  return patch{ { sample[0], sample[1], sample[2] }, sample[3] };
}

float
_limit (float value, float previous, float min = 0, float max = 2)
{
  return std::isnan (value) ? previous : std::clamp (value, min, max);
}

float
_luma (int stage, const settings &p, float y)
{
  if (stage == 0)
    return 1.f - p.gain[0] * y;
  if (stage == 1)
    return 2.f
           - std::log (.1842f)
                 / std::log (
                     std::max (p.gain[0] * y + p.lift[0] - 1.f, 1e-6f));
  return p.lift[0] / y;
}

void
_neutralize (int stage, settings &p, const patch &sample)
{
  for (int c = 0; c < 3; ++c)
    {
      auto &v = (p.*grades[stage])[c + 1];
      const float l = p.lift[c + 1] - 1.f, g = p.gain[c + 1],
                  gamma = p.gamma[c + 1], x = sample.color[c];
      if (stage == 1)
        v = _limit (2.f - std::log (sample.luma) / std::log (x * g + l), v,
                    .0001f, 2.f);
      else
        {
          const auto target = std::pow (sample.luma, 1.f / (2.f - gamma));
          v = _limit (stage == 0 ? 1.f + target - x * g
                                 : (target - l) / std::max (x, 1e-6f),
                      v);
        }
    }
}

void
_optimize_colors (settings &p, std::array<rgb, 3> samples)
{
  rgb grey{};
  for (int i = 0; i < 3; ++i)
    {
      for (auto &component : samples[i])
        component = std::pow (
            std::max (component * p.gain[0] + p.lift[0] - 1.f, 0.f),
            2.f - p.gamma[0]);
      grey[i] = .2880402f * samples[i][0] + .7118741f * samples[i][1]
                + .0000857f * samples[i][2];
    }

  // the three patch equations constrain each other through slope, offset and
  // power
  for (int c = 0; c < 3; ++c)
    {
      auto &g = p.gain[c + 1], &l = p.lift[c + 1], &gamma = p.gamma[c + 1];
      float offset = l - 1.f;
      for (int run = 0; run < 1000; ++run)
        {
          const float inv = 1.f / (2.f - gamma);
          g = _limit ((std::pow (grey[2], inv) - offset)
                          / std::max (samples[2][c], 1e-6f),
                      g, .75f, 1.25f);
          offset = _limit (std::pow (grey[0], inv) - samples[0][c] * g, offset,
                           -.025f, .025f);
          gamma = _limit (2.f
                              - std::log (std::max (grey[1], 1e-6f))
                                    / std::log (std::max (
                                        g * samples[1][c] + offset, 1e-6f)),
                          gamma, .75f, 1.25f);
        }
      l = 1.f + offset;
    }
}

enum class picker
{
  fulcrum,
  factor,
  hue,
  auto_luma,
  auto_color
};
enum class controls
{
  hsl,
  rgbl,
  both
};
enum class layout
{
  list,
  columns,
  tabs
};

constexpr auto group = "plugins/darkroom/colorbalance";
constexpr std::array<std::string_view, 3> control_names{ "HSL", "RGBL",
                                                         "BOTH" };
constexpr std::array<std::string_view, 3> layout_names{ "list", "columns",
                                                        "tabs" };

template <class Choice>
Choice
_read (const settings_store *store, const char *key,
       const std::array<std::string_view, 3> &choices)
{
  if (!store)
    return Choice{};
  const auto value = store->text (group, key);
  const auto choice = std::ranges::find (choices, value);
  return choice == choices.end () ? Choice{}
                                  : Choice (choice - choices.begin ());
}

template <class T> struct samples
{
  std::array<std::optional<T>, 3> values{};
  std::array<bool, 3> manual{};

  bool
  selected () const
  {
    return std::ranges::all_of (manual, std::identity{});
  }
};

struct grade_widgets
{
  GtkWidget *box = nullptr, *hue = nullptr, *saturation = nullptr;
  std::array<GtkWidget *, 3> color{};
  float h = 0, s = 0;
  rgb shown{ 1, 1, 1 };
};

struct field_widget
{
  const field_spec &field;
  GtkWidget *widget;
  double scale, center;

  double
  display (double value) const
  {
    return (std::clamp (value, field.min, field.max) - center) * scale;
  }
};

struct balance_panel : std::enable_shared_from_this<balance_panel>
{
  panel_context context;
  instance_id id;

  GtkWidget *root = nullptr, *mode_widget = nullptr, *master = nullptr;
  GtkWidget *title = nullptr, *slots = nullptr, *optimizer = nullptr;
  GtkWidget *auto_luma = nullptr, *auto_color = nullptr;
  GtkWidget *presentation = nullptr;
  std::array<grade_widgets, 3> grade_rows{};
  std::array<GtkWidget *, 3> short_labels{};
  std::vector<field_widget> fields{};
  gtk::connections links{};
  std::optional<gesture> active{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  samples<float> luma_samples{};
  samples<rgb> color_samples{};
  bool attached = true;
  controls selected
      = _read<controls> (context.preferences, "controls", control_names);
  layout arrangement
      = _read<layout> (context.preferences, "layout", layout_names);

  balance_panel (const panel_context &context_, instance_id id_)
      : context (context_), id (id_)
  {
  }

  template <class... Args, class Action>
  auto
  bind (Action action)
  {
    return
        [weak = weak_from_this (), action = std::move (action)] (Args... args)
      {
        if (auto self = weak.lock ();
            self && self->attached && self->context.find (self->id))
          action (*self, args...);
      };
  }

  void
  change (operation_values p, std::optional<gesture> token = {})
  {
    if (valid_operation (p))
      context.actions.send (context.editor.id (),
                            replace_settings{ id, std::move (p), token });
  }

  template <class Update>
  bauhaus::change
  edit (Update update)
  {
    return bind<drag_phase, double> (
        [update = std::move (update)] (balance_panel &self, drag_phase phase,
                                       double value)
          {
            if (phase == drag_phase::begin)
              {
                self.pending.reset ();
                self.active = self.context.actions.begin (
                    self.context.editor.id (), self.id);
              }
            else if (phase == drag_phase::update && self.active)
              {
                auto params = *self.context.find<operation_values> (self.id);
                update (self, params, value);
                self.change (std::move (params), self.active);
              }
            else if (const auto token = std::exchange (self.active, {}))
              self.context.actions.send (
                  self.context.editor.id (),
                  end_drag{ *token, phase == drag_phase::cancel });
          });
  }

  static GtkWidget *
  section (GtkWidget *box, const char *text)
  {
    auto *label = gtk_label_new (text);
    gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
    gtk_box_append (GTK_BOX (box), label);
    gtk_box_append (GTK_BOX (box),
                    gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
    return label;
  }

  GtkWidget *
  slider (GtkWidget *box, const field_spec &field, const operation_values &p,
          double center = 0, double sign = 1,
          std::vector<bauhaus::stop> stops = {})
  {
    field_widget f{ field, nullptr, field.display_scale * sign, center };
    const auto [lo, hi]
        = std::minmax ({ f.display (field.min), f.display (field.max) });
    const auto [soft_lo, soft_hi] = std::minmax (
        { f.display (field.soft_min), f.display (field.soft_max) });
    f.widget = bauhaus::slider (
        _ (field.label),
        { lo, hi, field.step * field.display_scale,
          f.display (std::get<float> (field.initial)), field.digits, soft_lo,
          soft_hi, field.suffix ? field.suffix : "" },
        f.display (p.get (field.key)),
        edit ([scale = f.scale, center, key = field.key] (
                  balance_panel &, operation_values &p_, double v)
                { p_.fields.at (key) = float (v / scale + center); }),
        std::move (stops));
    gtk::attach<field_address> (f.widget, id, field.key);
    gtk_widget_set_tooltip_text (f.widget, _ (field.tooltip));
    gtk_box_append (GTK_BOX (box), f.widget);
    fields.push_back (f);
    return f.widget;
  }

  void
  add_picker (GtkWidget *button, picker kind, int stage = 0)
  {
    gtk_widget_set_sensitive (button, bool (context.pick_area));
    links.push_back (gtk::connect (
        button, "clicked",
        bind (
            [kind, stage] (balance_panel &self)
              {
                self.pending = std::make_shared<const edit_session::snapshot> (
                    self.context.editor.current ());
                self.context.pick_area (
                    self.id, measurement_space::lab,
                    self.bind<const picker_values &> (
                        [ticket = std::weak_ptr (self.pending), kind,
                         stage] (balance_panel &p, const picker_values &v)
                          {
                            const auto start = ticket.lock ();
                            if (start && *start == p.context.editor.current ())
                              {
                                p.pending.reset ();
                                p.apply (kind, stage, v);
                              }
                          }));
              })));
  }

  GtkWidget *
  optimizer_row (const char *label, const char *tooltip, picker kind)
  {
    auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    auto *text = gtk_label_new (label);
    gtk_label_set_xalign (GTK_LABEL (text), 0);
    gtk_widget_set_hexpand (text, true);
    auto *button = bauhaus::picker_button (label);
    gtk_widget_set_tooltip_text (row, tooltip);
    gtk_box_append (GTK_BOX (row), text);
    gtk_box_append (GTK_BOX (row), button);
    gtk_box_append (GTK_BOX (optimizer), row);
    add_picker (button, kind);
    return text;
  }

  void
  apply (picker kind, int stage, const picker_values &v)
  {
    auto p = *context.find<settings> (id);
    const std::array luma{ v.minimum, v.mean, v.maximum };
    const auto sample
        = _prophoto (kind == picker::factor ? luma[stage] : v.mean);
    if (!sample)
      return;
    switch (kind)
      {
      case picker::fulcrum:
        {
          float y = 0;
          constexpr rgb weights{ .2880402f, .7118741f, .0000857f };
          for (int c = 0; c < 3; ++c)
            {
              const auto n = c + 1;
              const auto value = std::pow (
                  std::max (0.f, sample->color[c] * p.gain[n] * p.gain[0]
                                     + p.lift[n] + p.lift[0] - 2.f),
                  2.f - p.gamma[n] * p.gamma[0]);
              y += weights[c] * std::clamp (value, 0.f, 1.f);
            }
          p.grey = _limit (y * 100.f, p.grey, .1f, 100.f);
          break;
        }
      case picker::factor:
        {
          luma_samples.values[stage] = sample->luma;
          luma_samples.manual[stage] = true;
          auto &value = (p.*grades[stage])[0];
          value = _limit (_luma (stage, p, sample->luma), value);
          break;
        }
      case picker::hue:
        color_samples.values[stage] = sample->color;
        color_samples.manual[stage] = true;
        _neutralize (stage, p, *sample);
        break;
      case picker::auto_luma:
        for (int i = 0; i < 3; ++i)
          if (!luma_samples.values[i])
            {
              const auto measured = _prophoto (luma[i]);
              if (!measured)
                return;
              luma_samples.values[i] = measured->luma;
            }
        for (int run = 0; run < 100; ++run)
          for (int i : { 2, 0, 1 })
            {
              auto &value = (p.*grades[i])[0];
              value = _limit (_luma (i, p, *luma_samples.values[i]), value);
            }
        break;
      case picker::auto_color:
        for (auto &value : color_samples.values)
          if (!value)
            value = sample->color;
        _optimize_colors (p,
                          { *color_samples.values[0], *color_samples.values[1],
                            *color_samples.values[2] });
        break;
      }
    optimizer_labels ();
    change (p);
  }

  void
  optimizer_labels ()
  {
    gtk_label_set_text (GTK_LABEL (auto_luma),
                        luma_samples.selected ()
                            ? _ ("optimize luma from patches")
                            : _ ("optimize luma"));
    gtk_label_set_text (GTK_LABEL (auto_color),
                        color_samples.selected ()
                            ? _ ("neutralize colors from patches")
                            : _ ("neutralize colors"));
  }

  void
  reset ()
  {
    pending.reset ();
    luma_samples = {};
    color_samples = {};
    optimizer_labels ();
    show_controls (controls::hsl);
    bauhaus::set_choice (presentation, int (selected));
  }

  void
  show_controls (controls choice)
  {
    selected = choice;
    if (context.preferences)
      context.preferences->set_text (
          group, "controls", std::string (control_names[int (selected)]));
    visibility (context.find<settings> (id)->mode);
  }

  void
  gradient (grade_widgets &grade)
  {
    bauhaus::set_gradient (
        grade.saturation,
        { { 0, { .5f, .5f, .5f, 1 } }, { 1, tint_color (grade.h / 360.f) } });
  }

  void
  visibility (colorbalance_mode mode)
  {
    const bool sop = mode == colorbalance_mode::slope_offset_power;
    gtk_widget_set_visible (master, mode != colorbalance_mode::srgb);
    gtk_widget_set_visible (optimizer, sop);
    for (int i = 0; i < 3; ++i)
      {
        auto &g = grade_rows[i];
        gtk_widget_set_visible (g.hue, selected != controls::rgbl);
        gtk_widget_set_visible (g.saturation, selected != controls::rgbl);
        for (auto *channel : g.color)
          gtk_widget_set_visible (channel, selected != controls::hsl);
        if (short_labels[i])
          gtk_label_set_text (GTK_LABEL (short_labels[i]),
                              _ (sop ? cdl_labels[i] : lgg_labels[i]));
      }
  }

  void
  arrange (colorbalance_mode mode)
  {
    auto *previous = gtk_widget_get_first_child (slots);
    std::array<gtk::owned<GtkWidget>, 3> held{};
    for (int i = 0; i < 3; ++i)
      {
        auto *box = grade_rows[i].box;
        held[i] = gtk::hold (box);
        if (auto *parent = gtk_widget_get_parent (box))
          {
            if (GTK_IS_NOTEBOOK (previous))
              gtk_notebook_remove_page (GTK_NOTEBOOK (previous), 0);
            else
              gtk_box_remove (GTK_BOX (parent), box);
          }
      }
    if (previous)
      gtk_box_remove (GTK_BOX (slots), previous);
    short_labels = {};
    const bool list = arrangement == layout::list;
    const bool tabs = arrangement == layout::tabs;
    gtk_button_set_label (GTK_BUTTON (title),
                          list ? _ (sections[0])
                               : _ ("shadows / mid-tones / highlights"));
    auto *container = tabs ? gtk_notebook_new ()
                           : gtk_box_new (list ? GTK_ORIENTATION_VERTICAL
                                               : GTK_ORIENTATION_HORIZONTAL,
                                          4);
    if (tabs)
      gtk_notebook_set_scrollable (GTK_NOTEBOOK (container), true);
    else
      gtk_box_set_homogeneous (GTK_BOX (container), !list);
    gtk_box_append (GTK_BOX (slots), container);
    for (int i = 0; i < 3; ++i)
      {
        auto *box = grade_rows[i].box;
        if (tabs)
          {
            short_labels[i] = gtk_label_new ("");
            gtk_notebook_append_page (GTK_NOTEBOOK (container), box,
                                      short_labels[i]);
          }
        else if (list)
          {
            if (i != 0)
              section (container, _ (sections[i]));
            gtk_box_append (GTK_BOX (container), box);
          }
        else
          {
            auto *column = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
            gtk_box_append (GTK_BOX (container), column);
            short_labels[i] = section (column, "");
            gtk_box_append (GTK_BOX (column), box);
          }
        if (short_labels[i])
          gtk_widget_set_tooltip_text (short_labels[i], _ (sections[i]));
      }
    visibility (mode);
  }

  void
  refresh (const instance &item)
  {
    pending.reset ();
    const auto p = item.params.as<settings> ();
    bauhaus::set_choice (mode_widget, int (p.mode));
    for (const auto &f : fields)
      bauhaus::set_value (f.widget, f.display (item.params.get (f.field.key)));
    for (int i = 0; i < 3; ++i)
      {
        auto &g = grade_rows[i];
        const auto &q = p.*grades[i];
        const rgb color{ q[1], q[2], q[3] };
        if (g.shown == color)
          continue;
        g.shown = color;
        float v;
        gtk_rgb_to_hsv (color[0] / 2.f, color[1] / 2.f, color[2] / 2.f, &g.h,
                        &g.s, &v);
        // 2 min(L, 1-L) without rounding near-white lightness up to one
        const float delta = v * g.s;
        const float span = delta + 2 * std::min (v - delta, 1.f - v);
        g.s = delta > 0.f ? 100.f * (delta / span) : 0.f;
        g.h *= 360.f;
        bauhaus::set_value (g.hue, g.h);
        bauhaus::set_value (g.saturation, g.s);
        gradient (g);
      }
    visibility (p.mode);
  }

  void
  unbind ()
  {
    attached = false;
    if (const auto token = std::exchange (active, {}))
      context.actions.send (context.editor.id (), end_drag{ *token, true });
    pending.reset ();
    links.clear ();
    for (const auto &f : fields)
      bauhaus::set_change (f.widget, {});
    for (auto &g : grade_rows)
      {
        bauhaus::set_change (g.hue, {});
        bauhaus::set_change (g.saturation, {});
      }
  }

  GtkWidget *
  build (const instance &item)
  {
    const auto &spec = operation (settings::name);
    root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    std::vector<bauhaus::option> modes;
    for (const auto *choice : spec.fields.front ().choices)
      modes.push_back ({ int (modes.size ()), _ (choice) });
    const auto mode = item.params.as<settings> ().mode;
    mode_widget = bauhaus::chooser (
        _ ("mode"), modes, int (mode),
        bind<int> (
            [] (balance_panel &self, int v)
              {
                self.pending.reset ();
                auto p = *self.context.find<settings> (self.id);
                p.mode = colorbalance_mode (v);
                self.change (p);
              }),
        int (colorbalance_mode::slope_offset_power));
    gtk::attach<field_address> (mode_widget, id, spec.fields.front ().key);
    gtk_widget_set_tooltip_text (mode_widget,
                                 _ (spec.fields.front ().tooltip));
    gtk_box_append (GTK_BOX (root), mode_widget);

    presentation = bauhaus::chooser (
        _ ("color control sliders"),
        { { 0, _ ("HSL") }, { 1, _ ("RGBL") }, { 2, _ ("both") } },
        int (selected),
        bind<int> (
            [] (balance_panel &self, int v)
              {
                self.pending.reset ();
                self.show_controls (controls (v));
              }));
    gtk_widget_set_tooltip_text (presentation,
                                 _ ("color-grading mapping method"));
    gtk_box_append (GTK_BOX (root), presentation);

    master = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_append (GTK_BOX (root), master);
    section (master, _ ("master"));
    const auto &f = spec.fields;
    slider (master, f[1], item.params);
    slider (master, f[2], item.params);
    add_picker (bauhaus::add_picker (slider (master, f[3], item.params),
                                     _ ("contrast fulcrum")),
                picker::fulcrum);
    slider (master, f[4], item.params, 1, -1);

    title = gtk_button_new ();
    gtk_widget_add_css_class (title, "flat");
    gtk_widget_set_tooltip_text (title, _ ("click to cycle layout"));
    gtk_box_append (GTK_BOX (root), title);
    gtk_box_append (GTK_BOX (root),
                    gtk_separator_new (GTK_ORIENTATION_HORIZONTAL));
    links.push_back (gtk::connect (
        title, "clicked",
        bind (
            [] (balance_panel &self)
              {
                self.arrangement = layout ((int (self.arrangement) + 1)
                                           % layout_names.size ());
                if (self.context.preferences)
                  self.context.preferences->set_text (
                      group, "layout",
                      std::string (layout_names[int (self.arrangement)]));
                self.arrange (self.context.find<settings> (self.id)->mode);
              })));
    slots = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append (GTK_BOX (root), slots);
    for (int i = 0; i < 3; ++i)
      {
        auto &g = grade_rows[i];
        g.box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
        auto *factor
            = slider (g.box, f[5 + 4 * i], item.params, 1, 1,
                      { { 0, { 0, 0, 0, 1 } }, { 1, { 1, 1, 1, 1 } } });
        add_picker (bauhaus::add_picker (factor, _ ("factor")), picker::factor,
                    i);
        const auto tint = [i] (bool hue)
          {
            return [i, hue] (balance_panel &self, operation_values &params,
                             double value)
              {
                auto &row = self.grade_rows[i];
                (hue ? row.h : row.s) = float (value);
                auto p = params.as<settings> ();
                auto &grade = p.*grades[i];
                const auto c = tint_color (row.h / 360.f, row.s / 100.f);
                grade[1] = row.shown[0] = 2.f * c.red;
                grade[2] = row.shown[1] = 2.f * c.green;
                grade[3] = row.shown[2] = 2.f * c.blue;
                self.gradient (row);
                params = p;
              };
          };
        g.hue = bauhaus::slider (_ ("hue"), { 0, 360, 0, 0, 2, 0, 360, "°" },
                                 0, edit (tint (true)));
        bauhaus::set_hue_gradient (g.hue);
        gtk_widget_set_tooltip_text (g.hue, _ ("select the hue"));
        gtk_box_append (GTK_BOX (g.box), g.hue);
        add_picker (bauhaus::add_picker (g.hue, _ ("hue")), picker::hue, i);
        constexpr std::array saturation_limits{ 5, 20, 25 };
        g.saturation = bauhaus::slider (
            _ ("saturation"),
            { 0, 100, 0, 0, 2, 0, double (saturation_limits[i]), "%" }, 0,
            edit (tint (false)));
        gtk_widget_set_tooltip_text (g.saturation,
                                     _ ("select the saturation"));
        gtk_box_append (GTK_BOX (g.box), g.saturation);
        gradient (g);
        for (int c = 0; c < 3; ++c)
          {
            std::array<float, 3> high{}, low{ 1, 1, 1 };
            high[c] = 1;
            low[c] = 0;
            g.color[c] = slider (g.box, f[6 + 4 * i + c], item.params, 1, 1,
                                 { { 0, { low[0], low[1], low[2], 1 } },
                                   { .5, { 1, 1, 1, 1 } },
                                   { 1, { high[0], high[1], high[2], 1 } } });
          }
      }
    optimizer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_append (GTK_BOX (root), optimizer);
    section (optimizer, _ ("auto optimizers"));
    auto_luma = optimizer_row (
        _ ("optimize luma"),
        _ ("fit the whole histogram and center the average luma"),
        picker::auto_luma);
    auto_color
        = optimizer_row (_ ("neutralize colors"),
                         _ ("optimize the RGB curves to remove color casts"),
                         picker::auto_color);
    arrange (mode);
    refresh (item);
    return root;
  }
};
}

panel_content
colorbalance_panel (const panel_context &context, instance_id id)
{
  const auto state = std::make_shared<balance_panel> (context, id);
  auto *widget = state->build (present (context.find (id)));
  return { widget, [state] { state->unbind (); },
           [state] (const instance &item) { state->refresh (item); },
           state->mode_widget, [state] { state->reset (); } };
}
}
