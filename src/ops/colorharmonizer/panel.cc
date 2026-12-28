/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorharmonizer/panel.hpp"
#include "runtime/analysis.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
using settings = colorharmonizer_settings;
constexpr setting<bool> scope_sync{ "colorharmonizer", "sync_to_vectorscope",
                                    N_ ("vectorscope two-way sync"), true };
constexpr setting<bool> expand_saturation{ "colorharmonizer", "saturation",
                                           N_ ("saturation") };
constexpr std::array<const char *, 4> node_labels{ N_ ("hue 1"), N_ ("hue 2"),
                                                   N_ ("hue 3"),
                                                   N_ ("hue 4") };

static GdkRGBA
_rgba (const std::array<float, 3> &rgb)
{
  return { rgb[0], rgb[1], rgb[2], 1 };
}

static std::vector<bauhaus::stop>
_hue_gradient ()
{
  std::vector<bauhaus::stop> result;
  for (int i = 0; i <= 24; ++i)
    {
      const float t = i / 24.f;
      result.push_back ({ t, _rgba (harmony_colors (harmony_to_ucs (t))[1]) });
    }
  return result;
}

struct node_controls
{
  GtkWidget *mode_swatch, *custom_swatch, *row, *hue, *saturation;
  std::optional<float> previous{};
  GdkRGBA color{};
};

struct harmonizer_panel : std::enable_shared_from_this<harmonizer_panel>
{
  harmonizer_panel (const panel_context &c, instance_id target,
                    harmony_panel_services service)
      : context (c), id (target), services (std::move (service))
  {
  }

  panel_context context;
  instance_id id;
  harmony_panel_services services;
  bool bound = true, focused = false, sync = true;
  GtkWidget *rule = nullptr, *anchor = nullptr, *count = nullptr,
            *swatches = nullptr, *automatic = nullptr, *import = nullptr;
  std::array<node_controls, 4> nodes{};
  std::vector<GtkWidget *> pickers{};
  gtk::connections links{};
  std::function<void ()> disconnect{};
  std::optional<gesture> active{};
  std::shared_ptr<const edit_session::snapshot> picking{}, reading{};
  std::optional<settings> last{};
  std::optional<harmony_histogram> preview{};
  gtk::source detection{};
  bool enabled = false;

  std::optional<settings>
  current () const
  {
    return bound ? context.find<settings> (id) : std::nullopt;
  }

  void
  send (const settings &p) const
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ id, p, active });
  }

  void
  clear_pick ()
  {
    picking.reset ();
  }

  void
  finish (bool cancel)
  {
    if (const auto token = std::exchange (active, {}))
      context.actions.send (token->session, end_drag{ *token, cancel });
  }

  void
  drag (int index, bool saturation, drag_phase phase, double value)
  {
    if (phase == drag_phase::end || phase == drag_phase::cancel)
      {
        finish (phase == drag_phase::cancel);
        return;
      }
    auto p = current ();
    if (!p)
      return;
    if (phase == drag_phase::begin)
      {
        clear_pick ();
        active = context.actions.begin (context.editor.id (), id);
      }
    else if (active)
      {
        if (saturation)
          p->node_saturation[index] = float (value / 100);
        else if (index < 0)
          p->anchor_hue = harmony_to_ucs (float (value / 360));
        else
          p->custom_hue[index] = harmony_to_ucs (float (value / 360));
        send (*p);
      }
  }

  void
  change_rule (int value)
  {
    if (auto p = current (); p && p->rule != harmony_rule (value))
      {
        clear_pick ();
        if (harmony_rule (value) == harmony_rule::custom)
          enter_custom (*p, services.read_guide ? services.read_guide ()
                                                : harmony_guide{});
        else
          p->rule = harmony_rule (value);
        send (*p);
      }
  }

  void
  publish (const settings &p)
  {
    if (services.write_guide && services.reveal_scope)
      {
        services.reveal_scope (true);
        services.write_guide (harmony_to_guide (p));
      }
  }

  void
  set_focus (bool value)
  {
    focused = value;
    if (focused && sync && enabled)
      if (const auto p = current ())
        publish (*p);
  }

  void
  scope_changed (const harmony_guide &guide)
  {
    if (bound && sync && focused && enabled)
      if (auto p = current ())
        {
          import_harmony (*p, guide);
          clear_pick ();
          send (*p);
        }
  }

  void
  toggle_sync (bool value)
  {
    sync = value;
    if (context.preferences)
      context.preferences->set (scope_sync, sync);
    gtk_widget_set_sensitive (import, !sync && bool (services.read_guide));
    if (const auto p = current ())
      {
        if (sync)
          publish (*p);
        else if (services.write_guide && p->rule == harmony_rule::custom)
          services.write_guide ({});
      }
  }

  void
  import_scope ()
  {
    if (auto p = current (); p && !sync && services.read_guide)
      {
        const auto guide = services.read_guide ();
        if (std::holds_alternative<wheel_rule> (guide))
          {
            import_harmony (*p, guide);
            clear_pick ();
            send (*p);
          }
        if (services.reveal_scope)
          services.reveal_scope (false);
      }
  }

  void
  pick (int index, GtkWidget *area = nullptr)
  {
    const auto p = current ();
    if (!p)
      return;
    auto accept
        = [weak = weak_from_this (), index] (const std::array<float, 3> &rgb)
      {
        const auto s = weak.lock ();
        if (!s)
          return;
        s->clear_pick ();
        if (auto p = s->current ())
          {
            const float hue = harmony_picked_hue (
                rgb, s->context.editor.current ()->working);
            if (index < 0 && p->rule != harmony_rule::custom)
              p->anchor_hue = hue;
            else if (index >= 0 && p->rule == harmony_rule::custom
                     && index < p->num_custom_nodes)
              p->custom_hue[index] = hue;
            s->send (*p);
          }
      };
    if (area && context.pick_area)
      context.arm ({ area, id, measurement_space::working }, picking,
                   [accept] (const picked_colors &sample)
                     { accept (sample.input.mean); });
    else if (context.pick)
      {
        picking = std::make_shared<const edit_session::snapshot> (
            context.editor.current ());
        context.pick (id,
                      [ticket = std::weak_ptr (picking), accept,
                       &editor = context.editor] (const auto &value)
                        {
                          if (auto root = ticket.lock ();
                              root && *root == editor.current ())
                            accept (value);
                        });
      }
  }

  void
  auto_detect ()
  {
    if (!current () || reading)
      return;
    if (!services.read_histogram)
      {
        gtk_widget_grab_focus (automatic);
        if (!enabled)
          context.actions.send (context.editor.id (), set_enabled{ id, true });
        if (preview)
          {
            auto p = present (current ());
            detect_harmony (p, *preview);
            send (p);
          }
        else
          reading = std::make_shared<const edit_session::snapshot> (
              context.editor.current ());
        return;
      }
    reading = std::make_shared<const edit_session::snapshot> (
        context.editor.current ());
    gtk_widget_set_sensitive (automatic, false);
    services.read_histogram (
        id, *reading,
        [weak = weak_from_this (), ticket = std::weak_ptr (reading)] (
            std::optional<harmony_histogram> result)
          {
            const auto s = weak.lock ();
            const auto request = ticket.lock ();
            if (!s || !request)
              return;
            s->reading.reset ();
            gtk_widget_set_sensitive (s->automatic, true);
            if (result && *request == s->context.editor.current ())
              if (auto p = s->current ())
                {
                  detect_harmony (*p, *result);
                  s->send (*p);
                }
          });
  }

  void
  refresh (const instance &item)
  {
    if (!bound)
      return;
    if (!services.read_histogram && reading
        && *reading != context.editor.current ())
      reading.reset ();
    const auto p = item.params.as<settings> ();
    const bool custom = p.rule == harmony_rule::custom;
    const auto palette = palette_nodes (p);
    bauhaus::set_choice (rule, int (p.rule));
    bauhaus::set_value (anchor, 360. * harmony_to_ryb (p.anchor_hue));
    gtk_widget_set_visible (anchor, !custom);
    gtk_widget_set_visible (count, custom);
    gtk_widget_set_visible (swatches, !custom);

    for (int i = 0; i < int (nodes.size ()); ++i)
      {
        auto &node = nodes[i];
        const bool visible = i < palette.count;
        gtk_widget_set_visible (node.row, custom && visible);
        gtk_widget_set_visible (node.mode_swatch, !custom && visible);
        gtk_widget_set_visible (node.saturation, visible);
        bauhaus::set_value (node.hue, 360. * harmony_to_ryb (p.custom_hue[i]));
        bauhaus::set_value (node.saturation, 100. * p.node_saturation[i]);
        if (visible && node.previous != palette.hue[i])
          {
            node.previous = palette.hue[i];
            const auto colors = harmony_colors (palette.hue[i]);
            node.color = _rgba (colors[1]);
            bauhaus::set_gradient (node.saturation,
                                   { { 0., _rgba (colors[0]) },
                                     { .5, node.color },
                                     { 1., _rgba (colors[2]) } });
            gtk_widget_queue_draw (node.mode_swatch);
            gtk_widget_queue_draw (node.custom_swatch);
          }
      }

    const bool publish_guide
        = item.enabled && focused && sync
          && (!last || !enabled || last->rule != p.rule
              || last->anchor_hue != p.anchor_hue
              || last->custom_hue != p.custom_hue
              || last->num_custom_nodes != p.num_custom_nodes);
    last = p;
    enabled = item.enabled;
    if (publish_guide)
      publish (p);
  }

  void
  unbind ()
  {
    bound = false;
    clear_pick ();
    reading.reset ();
    detection = {};
    if (disconnect)
      std::exchange (disconnect, {}) ();
    links.clear ();
    for (auto *picker : pickers)
      unbind_input (picker);
    bauhaus::set_change (anchor, {});
    for (const auto &node : nodes)
      {
        bauhaus::set_change (node.hue, {});
        bauhaus::set_change (node.saturation, {});
      }
    finish (true);
  }
};

static GtkWidget *
_hue_slider (const std::shared_ptr<harmonizer_panel> &state, const char *label,
             int index, const std::vector<bauhaus::stop> &colors)
{
  auto *slider = bauhaus::slider (
      index < 0 ? label : "",
      { .max = 360., .step = .5, .digits = 1, .suffix = "°" }, 0,
      [weak = std::weak_ptr (state), index] (drag_phase phase, double value)
        {
          if (const auto s = weak.lock ())
            s->drag (index, false, phase, value);
        },
      colors);
  if (index >= 0)
    gtk_accessible_update_property (GTK_ACCESSIBLE (bauhaus::track (slider)),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  auto *picker = bauhaus::add_picker (slider, _ ("pick hue from image"));
  state->pickers.push_back (picker);
  gtk_widget_set_sensitive (picker, bool (state->context.pick));
  gtk_widget_set_tooltip_text (
      picker, _ ("pick hue from image, ctrl+click for an area"));
  state->links.push_back (gtk::connect (
      picker, "clicked", [s = state.get (), index] { s->pick (index); }));
  bind_input (picker, { .capture = true,
                        .press = [s = state.get (), index,
                                  picker] (pointer_sample sample)
                          {
                            if (!(sample.modifiers & GDK_CONTROL_MASK))
                              return false;
                            s->pick (index, picker);
                            return true;
                          } });
  gtk_widget_set_hexpand (slider, true);
  return slider;
}

static GtkWidget *
_swatch (const std::shared_ptr<harmonizer_panel> &state, int i)
{
  return drawing_area (
      _ (node_labels[i]), 24, 24,
      [weak = std::weak_ptr (state), i] (const paint_context &paint)
        {
          if (const auto s = weak.lock ())
            {
              const auto &color = s->nodes[i].color;
              cairo_set_source_rgb (paint.cr, color.red, color.green,
                                    color.blue);
              cairo_paint (paint.cr);
            }
        });
}
}

panel_content
colorharmonizer_panel (const panel_context &context, instance_id id)
{
  return colorharmonizer_panel (context, id,
                                context.harmony ? *context.harmony
                                                : harmony_panel_services{});
}

panel_content
colorharmonizer_panel (const panel_context &context, instance_id id,
                       harmony_panel_services services)
{
  auto panel = field_panel (context, id);
  auto state
      = std::make_shared<harmonizer_panel> (context, id, std::move (services));
  auto *box = GTK_BOX (panel.widget);
  auto *rule_row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  const auto p = present (state->current ());
  std::vector<bauhaus::option> options;
  const auto &fields = operation (settings::name).fields;
  for (const auto *label : fields.front ().choices)
    options.push_back ({ int (options.size ()), _ (label) });
  state->rule = bauhaus::chooser (
      _ ("harmony rule"), options, int (p.rule),
      [weak = std::weak_ptr (state)] (int choice)
        {
          if (auto s = weak.lock ())
            s->change_rule (choice);
        },
      int (settings{}.rule));
  gtk_widget_set_hexpand (state->rule, true);
  state->automatic = gtk_button_new_from_icon_name ("camera-photo-symbolic");
  gtk_widget_set_tooltip_text (state->automatic,
                               _ ("detect harmony from the image"));
  if (!state->services.read_histogram)
    {
      auto *focus = gtk_event_controller_focus_new ();
      state->links.push_back (gtk::connect (focus, "leave", [s = state.get ()]
                                              { s->reading.reset (); }));
      gtk_widget_add_controller (panel.widget, focus);
      panel.reading = [state] (const typed_settings *value)
        {
          state->detection = {};
          state->preview
              = value ? std::optional (value->as<harmony_histogram> ())
                      : std::nullopt;
          if (value && state->reading)
            state->detection = gtk::idle (
                [s = state.get ()]
                  {
                    const auto request = std::exchange (s->reading, {});
                    if (request && *request == s->context.editor.current ()
                        && s->preview)
                      s->auto_detect ();
                  });
        };
    }
  state->links.push_back (gtk::connect (
      state->automatic, "clicked", [s = state.get ()] { s->auto_detect (); }));
  gtk_box_append (rule_row, state->rule);
  gtk_box_append (rule_row, state->automatic);
  gtk_box_prepend (box, GTK_WIDGET (rule_row));
  panel.primary = state->rule;

  const auto gradient = _hue_gradient ();
  state->anchor = _hue_slider (state, _ ("anchor hue"), -1, gradient);
  gtk_widget_set_name (state->anchor, "anchor-hue");
  gtk_box_insert_child_after (box, state->anchor, GTK_WIDGET (rule_row));
  state->count = field_control (panel, "num_custom_nodes");
  gtk_box_reorder_child_after (box, state->count, state->anchor);
  state->swatches = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_insert_child_after (box, state->swatches, state->count);

  gtk_box_reorder_child_after (box,
                               field_control (panel, "neutral_protection"),
                               field_control (panel, "pull_width"));

  auto *expand = GTK_EXPANDER (gtk_expander_new (_ ("saturation")));
  auto *saturation = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_expander_set_child (expand, GTK_WIDGET (saturation));
  gtk_box_append (box, GTK_WIDGET (expand));
  if (context.preferences)
    {
      gtk_expander_set_expanded (expand,
                                 context.preferences->get (expand_saturation));
      state->links.push_back (gtk::connect (
          expand, "notify::expanded",
          [prefs = context.preferences] (GtkExpander *widget)
            {
              prefs->set (expand_saturation,
                          bool (gtk_expander_get_expanded (widget)));
            }));
    }

  auto *above = state->swatches;
  for (int i = 0; i < int (state->nodes.size ()); ++i)
    {
      auto &node = state->nodes[i];
      node.mode_swatch = _swatch (state, i);
      gtk_widget_set_hexpand (node.mode_swatch, true);
      gtk_box_append (GTK_BOX (state->swatches), node.mode_swatch);

      node.row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
      node.custom_swatch = _swatch (state, i);
      node.hue = _hue_slider (state, _ (node_labels[i]), i, gradient);
      gtk_widget_set_name (node.hue, node_labels[i]);
      gtk_box_append (GTK_BOX (node.row), node.custom_swatch);
      gtk_box_append (GTK_BOX (node.row), node.hue);
      gtk_box_insert_child_after (box, node.row, above);
      above = node.row;

      node.saturation = bauhaus::slider (
          _ (node_labels[i]),
          { .max = 200, .step = 1, .reset = 100, .suffix = "%" }, 100,
          [weak = std::weak_ptr (state), i] (drag_phase phase, double value)
            {
              if (auto s = weak.lock ())
                s->drag (i, true, phase, value);
            });
      gtk_box_append (saturation, node.saturation);
    }

  auto *sync_row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  auto *sync = GTK_CHECK_BUTTON (
      gtk_check_button_new_with_label (_ (scope_sync.label)));
  gtk_widget_set_hexpand (GTK_WIDGET (sync), true);
  state->sync = !context.preferences || context.preferences->get (scope_sync);
  gtk_check_button_set_active (sync, state->sync);
  state->import = gtk_button_new_from_icon_name ("view-refresh-symbolic");
  gtk_widget_set_tooltip_text (state->import,
                               _ ("import the vectorscope harmony"));
  gtk_widget_set_sensitive (state->import,
                            !state->sync && bool (state->services.read_guide));
  gtk_widget_set_sensitive (GTK_WIDGET (sync),
                            bool (state->services.watch_scope));
  state->links.push_back (gtk::connect (
      sync, "toggled", [s = state.get ()] (GtkCheckButton *button)
        { s->toggle_sync (gtk_check_button_get_active (button)); }));
  state->links.push_back (gtk::connect (
      state->import, "clicked", [s = state.get ()] { s->import_scope (); }));
  gtk_box_append (sync_row, GTK_WIDGET (sync));
  gtk_box_append (sync_row, state->import);
  gtk_box_insert_child_after (box, GTK_WIDGET (sync_row), above);

  state->refresh (present (context.find (id)));
  if (state->services.watch_scope)
    state->disconnect = state->services.watch_scope (
        id,
        [weak = std::weak_ptr (state)] (bool focused)
          {
            if (auto s = weak.lock ())
              s->set_focus (focused);
          },
        [weak = std::weak_ptr (state)] (const harmony_guide &guide)
          {
            if (auto s = weak.lock ())
              s->scope_changed (guide);
          });

  panel.refresh
      = [base = std::move (panel.refresh), state] (const instance &item)
    {
      base (item);
      state->refresh (item);
    };
  panel.unbind = [base = std::move (panel.unbind), state]
    {
      state->unbind ();
      base ();
    };
  return panel;
}
}
