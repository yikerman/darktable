/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/denoiseprofile/panel.hpp"
#include "ops/denoiseprofile/process.h"
#include "ui/panels/denoise_graph.hpp"
#include "ui/panels/tabs.hpp"

#include <format>

namespace dt::ops
{
std::span<const panel_element>
denoiseprofile_actions ()
{
  static constexpr std::array tabs{
    tab_element ("channel/all", N_ ("all")),
    tab_element ("channel/red", N_ ("red")),
    tab_element ("channel/green", N_ ("green")),
    tab_element ("channel/blue", N_ ("blue"))
  };
  return tabs;
}

namespace
{
const setting<int> graph_height{ "plugins/darkroom/denoiseprofile",
                                 "graphheight",
                                 N_ ("height of denoise (profiled) wavelets"),
                                 200,
                                 100,
                                 300 };

const setting<bool> show_variance{ "plugins/darkroom/denoiseprofile",
                                   "show_compute_variance_mode",
                                   N_ ("show the compute variance mode"),
                                   false };
using s = denoiseprofile_settings;

using readout = std::array<GtkLabel *, 3>;

std::string
_auto_name (const input_facts &facts, bool compensate)
{
  const auto selected = select_noise (facts, compensate);
  if (selected.source == noise_source::embedded)
    return _ ("DNG noise profile");
  if (selected.source == noise_source::generic)
    return _ ("generic poissonian");
  const bool measured = selected.source == noise_source::measured;
  if (selected.shift)
    {
      g_autofree char *text = g_strdup_printf (
          measured ? _ ("found ISO %d (ISO %d %+d EV)")
                   : _ ("interpolated ISO %d (ISO %d %+d EV)"),
          selected.iso, int (facts.iso), -selected.shift);
      return text;
    }
  g_autofree char *text = g_strdup_printf (
      measured ? _ ("found ISO %d") : _ ("interpolated ISO %d"), selected.iso);
  return text;
}

typed_settings
_variance (device_chain &chain, const image_buffer &input,
           const bound_operation &op, const operation_context &context,
           const memory_budget &budget, std::stop_token stop)
{
  // sum_channels has a partial for each row on CPU, each column on a device
  const auto lines = chain.target () == backend::cpu ? input.bounds ().height
                                                     : input.bounds ().width;
  const auto scratch = budget.reserve (
      2 * 3 * sizeof (float) * (std::size_t (lines) + 1), stop);
  return typed_settings (
      denoiseprofile_variance (chain, input, op.settings.as<s> (), context));
}

struct controls
{
  panel_context context;
  instance_id id;
  denoise_graph<s> graph{ graph_height, nullptr, context, id };
  GtkWidget *profile = nullptr, *mode = nullptr, *variance = nullptr;
  GtkCheckButton *compensate = nullptr, *adaptive = nullptr;
  std::vector<noise_profile> manual{};
  gtk::connections links{};
  bool attached = true;
  std::function<void ()> cancel{};
  bool measure
      = context.preferences && context.preferences->get (show_variance);
  const input_facts &
  facts () const
  {
    static const input_facts empty{};
    return context.original ? context.original->facts : empty;
  }
  void
  change (auto update)
  {
    if (!attached)
      return;
    if (auto p = context.find<s> (id))
      {
        update (*p);
        context.actions.send (context.editor.id (),
                              replace_settings{ id, *p });
      }
  }

  GtkCheckButton *
  toggle (const char *key, bool s::*member)
  {
    const auto &field = slider_spec (s::name, key);
    auto *widget = gtk_check_button_new ();
    auto *button = GTK_CHECK_BUTTON (widget);
    auto *label = gtk_label_new (_ (field.label));
    gtk_label_set_xalign (GTK_LABEL (label), 0);
    gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
    gtk_check_button_set_child (button, label);
    gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ (field.label), -1);
    gtk_widget_set_tooltip_text (widget, _ (field.tooltip));
    gtk::attach<field_address> (widget, id, key);
    links.push_back (gtk::connect (
        button, "toggled",
        [this, member] (GtkCheckButton *self)
          {
            const bool selected = gtk_check_button_get_active (self);
            if (auto p = context.find<s> (id); p && (*p).*member != selected)
              change ([=] (s &v) { v.*member = selected; });
          }));
    return button;
  }

  void
  refresh (const s &p, const panel_content &fields, bool reset = false)
  {
    if (!attached)
      return;
    gtk_check_button_set_active (adaptive, p.wb_adaptive_anscombe);
    gtk_check_button_set_active (compensate, p.compensate_hilite_pres);
    const auto name = _auto_name (facts (), p.compensate_hilite_pres);
    auto *items
        = GTK_STRING_LIST (gtk_drop_down_get_model (GTK_DROP_DOWN (profile)));
    if (name != gtk_string_list_get_string (items, 0))
      {
        const std::array text{ name.c_str (),
                               static_cast<const char *> (nullptr) };
        gtk_string_list_splice (items, 0, 1, text.data ());
      }
    if (p.profile)
      {
        const auto it = std::ranges::find (manual, *p.profile);
        if (it == manual.end ())
          gtk_drop_down_set_selected (GTK_DROP_DOWN (profile),
                                      GTK_INVALID_LIST_POSITION);
        else
          bauhaus::set_choice (profile, 1 + int (it - manual.begin ()));
      }
    else
      bauhaus::set_choice (profile, 0);
    auto *modes
        = GTK_STRING_LIST (gtk_drop_down_get_model (GTK_DROP_DOWN (mode)));
    const bool variance_mode = p.mode == denoise_mode::variance;
    if (variance_mode
        && g_list_model_get_n_items (G_LIST_MODEL (modes))
               == int (denoise_mode::variance))
      gtk_string_list_append (modes, _ ("compute variance"));
    bauhaus::set_choice (mode, int (p.mode));
    if (!measure && !variance_mode
        && g_list_model_get_n_items (G_LIST_MODEL (modes))
               > int (denoise_mode::variance))
      gtk_string_list_remove (modes, int (denoise_mode::variance));
    const bool nlm = p.mode == denoise_mode::nlmeans;
    for (auto key : { "radius", "nbhood", "scattering" })
      gtk_widget_set_visible (field_control (fields, key), nlm);
    gtk_widget_set_visible (field_control (fields, "central_pixel_weight"),
                            nlm || p.mode == denoise_mode::nlmeans_auto);
    gtk_widget_set_visible (field_control (fields, "wavelet_color_mode"),
                            p.wavelets ());
    graph.show (p.wavelets (), p.wavelet_color_mode == denoise_color::yuv,
                reset);
    gtk_widget_set_visible (field_control (fields, "overshooting"),
                            p.automatic ());
    for (auto key : { "shadows", "bias" })
      gtk_widget_set_visible (field_control (fields, key), !p.automatic ());
    gtk_widget_set_visible (variance, p.mode == denoise_mode::variance);
    denoiseprofile_reading (fields.widget, {});
  }
};
}

void
denoiseprofile_reading (GtkWidget *panel,
                        std::optional<std::array<float, 3>> variance)
{
  if (auto *labels = gtk::attached<readout> (panel))
    for (int i = 0; i < 3; ++i)
      gtk_label_set_text (
          (*labels)[i],
          variance ? std::format ("{:.2f}", (*variance)[i]).c_str () : "");
}

panel_content
denoiseprofile_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  const auto p = present (context.find<s> (id));
  auto state = std::make_shared<controls> (context, id);
  auto *box = GTK_BOX (fields.widget);
  const auto &facts = state->facts ();
  std::vector<bauhaus::option> profiles{
    { 0, _auto_name (facts, p.compensate_hilite_pres) }
  };
  for (const auto &sample : noise_profiles (facts))
    {
      state->manual.push_back (sample.noise);
      profiles.push_back ({ int (state->manual.size ()), sample.name });
    }
  if (facts.dng_noise)
    {
      state->manual.emplace_back ();
      profiles.push_back (
          { int (state->manual.size ()), _ ("generic poissonian") });
    }
  const auto &profile = slider_spec (s::name, "profile");
  state->profile = bauhaus::chooser (
      _ (profile.label), profiles, 0,
      [weak = std::weak_ptr (state)] (int index)
        {
          if (auto owner = weak.lock ())
            owner->change (
                [&] (s &v)
                  {
                    v.profile = index
                                    ? std::optional (owner->manual[index - 1])
                                    : std::nullopt;
                  });
        });
  gtk_widget_set_tooltip_text (state->profile, _ (profile.tooltip));
  gtk::attach<field_address> (state->profile, id, "profile");

  const auto &mode = slider_spec (s::name, "mode");
  std::vector<bauhaus::option> modes;
  for (const auto *name : mode.choices)
    modes.push_back ({ int (modes.size ()), _ (name) });
  state->mode = bauhaus::chooser (
      _ (mode.label), modes, int (p.mode),
      [weak = std::weak_ptr (state)] (int selected)
        {
          if (auto owner = weak.lock ())
            owner->change ([=] (s &v) { v.mode = denoise_mode (selected); });
        },
      int (s{}.mode));
  gtk_widget_set_tooltip_text (state->mode, _ (mode.tooltip));
  gtk::attach<field_address> (state->mode, id, "mode");
  state->adaptive
      = state->toggle ("wb_adaptive_anscombe", &s::wb_adaptive_anscombe);
  state->compensate
      = state->toggle ("compensate_hilite_pres", &s::compensate_hilite_pres);
  gtk_widget_set_visible (GTK_WIDGET (state->compensate),
                          facts.highlight_bias >= 1);
  for (auto *w : { state->mode, GTK_WIDGET (state->adaptive),
                   GTK_WIDGET (state->compensate), state->profile })
    gtk_box_prepend (box, w);

  state->graph.insert (box, field_control (fields, "wavelet_color_mode"),
                       _ ("denoise (profiled) graph"));
  state->variance = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  auto *measure = GTK_BOX (state->variance);
  gtk_box_append (measure, gtk_label_new (_ (
                               "use only with a perfectly\nuniform image if "
                               "you want to\nestimate the noise variance.")));
  readout labels;
  const std::array titles{ _ ("variance red: "), _ ("variance green: "),
                           _ ("variance blue: ") };
  const std::array tips{ _ ("variance computed on the red channel"),
                         _ ("variance computed on the green channel"),
                         _ ("variance computed on the blue channel") };
  for (int c = 0; c < 3; ++c)
    {
      auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
      gtk_box_append (row, gtk_label_new (titles[c]));
      auto *value = gtk_label_new (nullptr);
      gtk_widget_set_tooltip_text (value, tips[c]);
      labels[c] = GTK_LABEL (value);
      gtk_box_append (row, value);
      gtk_box_append (measure, GTK_WIDGET (row));
    }
  gtk::attach<readout> (fields.widget, labels);
  gtk_box_append (box, state->variance);
  state->refresh (p, fields);
  fields.primary = state->profile;
  fields.reset = [state, fields]
    {
      if (auto now = state->context.find<s> (state->id))
        state->refresh (*now, fields, true);
    };
  fields.refresh = [state, fields] (const instance &item)
    {
      fields.refresh (item);
      state->refresh (item.params.as<s> (), fields);
    };
  if (context.analyze)
    fields.preview = [state, panel = fields.widget] (const view_frame *frame)
      {
        if (auto cancel = std::exchange (state->cancel, {}))
          cancel ();
        denoiseprofile_reading (panel, {});
        if (!frame || !state->context.preferences
            || !state->context.preferences->get (show_variance))
          return;
        const auto *item = state->context.find (state->id);
        if (!item || !item->enabled
            || item->params.as<s> ().mode != denoise_mode::variance)
          return;
        state->cancel = state->context.analyze (
            state->id, measurement_grid::native, _variance,
            [panel] (const typed_settings *result)
              {
                if (result)
                  denoiseprofile_reading (panel,
                                          result->as<std::array<float, 3>> ());
              });
      };
  fields.unbind
      = [state, panel = fields.widget, unbind = std::move (fields.unbind)]
    {
      if (state->cancel)
        state->cancel ();
      denoiseprofile_reading (panel, {});
      state->attached = false;
      state->links.clear ();
      state->graph.unbind ();
      gtk::detach<readout> (panel);
      unbind ();
    };
  bind_tabs (fields, context, id, state->graph.rgb,
             { .elements = denoiseprofile_actions (), .focusable = true });
  bind_tabs (fields, context, id, state->graph.yuv,
             { .elements = {}, .focusable = true });
  return fields;
}
}
