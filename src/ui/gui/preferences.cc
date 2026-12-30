/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/preferences.hpp"
#include "catalog/edit_presets.h"
#include "ui/gui/desktop/input.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presets.hpp"
#include "ui/gui/shortcuts.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/gui/welcome.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
std::vector<setting_choice>
_output_choices ()
{
  std::vector<setting_choice> list;
  for (auto [type, name] : files::profiles)
    if (files::output_choice (type, false) && type != DT_COLORSPACE_FILE)
      list.push_back ({ type, name });
  return list;
}

const setting<int> output{ "import",           "output", N_ ("output profile"),
                           DT_COLORSPACE_SRGB, 0,        0,
                           _output_choices () };
const setting<bool> ignore_jpeg{ "import", "ignore_jpeg",
                                 N_ ("ignore JPEG files in folders") };
const setting<std::string> metadata[]{
  { "import", "artist", N_ ("artist") },
  { "import", "copyright", N_ ("copyright") },
  { "import", "title", N_ ("title") },
  { "import", "description", N_ ("description") }
};

const setting<int> device{ "processing",
                           "device",
                           N_ ("device"),
                           int (backend::cpu),
                           0,
                           0,
                           { { 0, "CPU" }, { 1, "OpenCL" }, { 2, "Vulkan" } },
                           {},
                           welcome_page::workflow };
const setting<int> tile{
  "processing", "tile", N_ ("tile size (pixels)"), execution_options{}.edge,
  32,           8192
};
const setting<int> work{ "processing",
                         "work_mib",
                         N_ ("working memory (MiB)"),
                         int (execution_options{}.work_bytes >> 20),
                         64,
                         65536 };
const setting<int> cache{ "processing",
                          "cache_mib",
                          N_ ("cache (MiB)"),
                          int (execution_options{}.cache_bytes >> 20),
                          0,
                          65536 };

const setting<int> monitor{
  "display", "type", N_ ("profile"),    DT_COLORSPACE_LIN_REC709,
  0,         0,      _output_choices ()
};
const setting<int> monitor_source{
  "ui_last",
  "display_profile_source",
  N_ ("method to use for getting the display profile"),
  int (display_profile_source::all),
  0,
  0,
  { { int (display_profile_source::all), N_ ("all"), "all" },
    { int (display_profile_source::xatom), N_ ("xatom"), "xatom" },
    { int (display_profile_source::colord), N_ ("colord"), "colord" } }
};
const setting<int> second_source{ "ui_last",
                                  "display2_profile_source",
                                  N_ ("second display profile source"),
                                  monitor_source.initial,
                                  0,
                                  0,
                                  monitor_source.choices };
const setting<std::string> monitor_icc{
  "ui_last", "display_profile_file", N_ ("display profile file"), {}, {}, {},
  {},        file_choice::open
};
const setting<int> intent{ "display",
                           "intent",
                           N_ ("intent"),
                           DT_INTENT_RELATIVE_COLORIMETRIC,
                           0,
                           0,
                           { { 0, N_ ("perceptual") },
                             { 1, N_ ("relative colorimetric") },
                             { 2, N_ ("saturation") },
                             { 3, N_ ("absolute colorimetric") } } };
const setting<bool> bpc{ "display", "bpc", N_ ("black point compensation") };
const setting<int> peak{ "display",
                         "peak",
                         N_ ("peak (nits)"),
                         int (DT_HDR_REFERENCE_WHITE_NITS),
                         int (DT_HDR_REFERENCE_WHITE_NITS),
                         int (DT_HDR_PQ_PEAK_NITS) };

const std::vector<setting_choice> accents{
  { 0, N_ ("default") }, { 1, N_ ("light") }, { 2, N_ ("dark") },
  { 3, N_ ("green") },   { 4, N_ ("blue") },  { 5, N_ ("yellow") },
  { 6, N_ ("orange") }
};
const setting<int> colors{ "ui",
                           "palette",
                           N_ ("theme"),
                           0,
                           0,
                           0,
                           { { 0, N_ ("gray") },
                             { 1, N_ ("dark") },
                             { 2, N_ ("darker") },
                             { 3, N_ ("high contrast") } },
                           {},
                           welcome_page::theme };
const setting<bool> compact{ "ui", "compact", N_ ("compact spacing") };
const setting<bool> icons{ "ui", "icons", N_ ("module icons") };
const setting<bool> rounded{ "ui", "rounded", N_ ("rounded headers") };
const setting<bool> tooltips{ "ui", "tooltips", N_ ("tooltips"), true };
const setting<int> highlight{
  "ui", "accent", N_ ("accent"), 0, 0, 0, accents
};
const setting<int> focused{ "ui", "focused", N_ ("focused module"), 0, 0,
                            0,    accents };
const setting<int> expanded{ "ui", "expanded", N_ ("expanded module"), 0, 0,
                             0,    accents };
const setting<std::string> stylesheet{
  "ui", "stylesheet", N_ ("custom stylesheet"), {}, {},
  {},   {},           file_choice::open
};

void
_apply_processing (desk &d)
{
  const auto &s = d.settings ();
  execution_options options;
  options.device = backend (s.get (device));
  options.edge = s.get (tile);
  options.work_bytes = std::size_t (s.get (work)) << 20;
  options.cache_bytes = std::size_t (s.get (cache)) << 20;
  d.set_engine (std::make_shared<render_dispatch> (options));
  set_workflow (d.store (), pixel_workflow (s.get (workflow_choice)),
                s.get (per_camera),
                s.text ("plugins/darkroom/spektrafilm", "default_pack"));
  if (auto *room = d.editor ())
    {
      room->layouts ().refresh_workflow ();
      room->set_panels (editor_panels ());
    }
}

void
_apply_display (desk &d)
{
  auto &s = d.settings ();
  if (s.text ("display", "type") == std::to_string (DT_COLORSPACE_FILE))
    {
      s.set (monitor_icc, s.text ("ui_last", "display_profile_file",
                                  s.text ("display", "profile")));
      s.set_text ("display", "type", std::to_string (monitor.initial));
    }
  auto target
      = bind_target ({ dt_colorspaces_color_profile_type_t (s.get (monitor)),
                       "", dt_iop_color_intent_t (s.get (intent)), s.get (bpc),
                       float (s.get (peak)) });
  d.set_monitor (
      std::move (target), display_profile_source (s.get (monitor_source)),
      display_profile_source (s.get (second_source)), s.get (monitor_icc));
}

void
_apply_interface (desk &d)
{
  const auto &s = d.settings ();
  auto *window = GTK_WIDGET (d.window ());
  const auto error = apply_theme (
      gtk_widget_get_display (window),
      { palette (s.get (colors)), s.get (icons), s.get (compact),
        s.get (rounded), accent (s.get (highlight)), accent (s.get (focused)),
        accent (s.get (expanded)), s.get (stylesheet) });
  if (!error.empty ())
    throw std::invalid_argument (error);
  set_tooltips_enabled (window, s.get (tooltips));
}

void
_toggle_tooltips (const action_call &c)
{
  auto &s = c.host.settings ();
  const bool enabled = !s.get (tooltips);
  s.set (tooltips, enabled);
  set_tooltips_enabled (GTK_WIDGET (c.host.window ()), enabled);
  c.host.toast (enabled ? _ ("tooltips on") : _ ("tooltips off"));
}
}

import_options
import_defaults (const settings_store &s)
{
  import_options options;
  options.output = dt_colorspaces_color_profile_type_t (s.get (output));
  ingest::apply_parameters (s, options);
  options.ignore_jpeg = s.get (ignore_jpeg);
  for (const auto &field : metadata)
    if (auto value = s.get (field);
        !value.empty () && !options.formulas.contains (field.key))
      options.metadata.emplace (field.key, std::move (value));
  return options;
}

std::function<void (settings_store &)>
edit_settings (GtkBox *body, const std::vector<any_setting> &values,
               const settings_store &current)
{
  using namespace files;
  std::vector<std::function<void (settings_store &)>> stores;
  const auto add
      = [&] (auto store) { stores.emplace_back (std::move (store)); };
  for (const auto &any : values)
    std::visit (
        [&]<typename T> (const setting<T> *v)
          {
            const auto value = current.get (*v);
            if constexpr (std::is_same_v<T, bool>)
              {
                auto *control = toggle (body, _ (v->label), value);
                add ([=] (settings_store &s) { s.set (*v, read (control)); });
              }
            else if constexpr (std::is_same_v<T, std::string>)
              {
                auto *control
                    = v->path ? path (body, _ (v->label), *v->path, value)
                              : text (body, _ (v->label), value);
                add ([=] (settings_store &s) { s.set (*v, read (control)); });
              }
            else if constexpr (std::is_same_v<T, double>)
              {
                auto *control = number (body, _ (v->label),
                                        int (std::floor (v->minimum)),
                                        int (std::ceil (v->maximum)), 0);
                gtk_spin_button_set_digits (control, 2);
                gtk_spin_button_set_range (control, v->minimum, v->maximum);
                gtk_spin_button_set_increments (
                    control, (v->maximum - v->minimum) / 100,
                    (v->maximum - v->minimum) / 10);
                gtk_spin_button_set_value (control, value);
                add ([=] (settings_store &s)
                       { s.set (*v, gtk_spin_button_get_value (control)); });
              }
            else if (v->choices.empty ())
              {
                auto *control = number (body, _ (v->label), v->minimum,
                                        v->maximum, value);
                add ([=] (settings_store &s) { s.set (*v, read (control)); });
              }
            else
              {
                std::vector<const char *> names;
                for (const auto &c : v->choices)
                  names.push_back (_ (c.label));
                const auto index = std::ranges::find (v->choices, value,
                                                      &setting_choice::value)
                                   - v->choices.begin ();
                auto *control = choice (body, _ (v->label), names, index);
                if (!v->choices.front ().key.empty ())
                  {
                    const auto reset
                        = std::ranges::find (v->choices, v->initial,
                                             &setting_choice::value)
                          - v->choices.begin ();
                    g_autoptr (GList) labels
                        = gtk_widget_list_mnemonic_labels (
                            GTK_WIDGET (control));
                    bind_input (
                        GTK_WIDGET (labels->data),
                        { .double_click
                          = [box = gtk::weak (control), reset] (pointer_sample)
                            {
                              if (box)
                                gtk_drop_down_set_selected (box.get (), reset);
                            } });
                  }
                add ([=] (settings_store &s)
                       { s.set (*v, v->choices[read (control)].value); });
              }
          },
        any);
  return [stores = std::move (stores)] (settings_store &s)
    {
      for (const auto &store : stores)
        store (s);
    };
}

void
show_preferences (desk &owner)
{
  files::form dialog (owner.window (), _ ("preferences"));
  if (shortcuts::service (owner))
    files::button (dialog.buttons, _ ("shortcuts"),
                   [&owner, window = dialog.window]
                     { shortcuts::show_editor (owner, {}, window); });
  std::vector<std::function<void (settings_store &)>> groups;
  for (const auto *p : owner.opened ().parts)
    for (const auto &group : p->settings)
      {
        auto *section = files::section (dialog.body, _ (group.label));
        groups.push_back (
            edit_settings (section, group.values, owner.settings ()));
        if (group.controls)
          group.controls (owner, section);
      }
  dialog.accept (_ ("apply"),
                 [&owner, groups = std::move (groups)]
                   {
                     owner.change_settings (
                         [&] (settings_store &s)
                           {
                             for (const auto &store : groups)
                               store (s);
                           });
                   });
}

namespace parts
{
extern const part preferences{
  .actions = { { "preferences",
                 N_ ("preferences"),
                 [] (const action_call &c) { show_preferences (c.host); },
                 {},
                 { { GDK_KEY_comma, GDK_CONTROL_MASK } },
                 action_place::toolbar_end,
                 100,
                 {},
                 {},
                 [] (const paint_context &ctx)
                   {
                     auto *cr = ctx.cr;
                     cairo_translate (cr, .5, .5);
                     cairo_rotate (cr, G_PI / 12);
                     for (int i = 0; i < 12; ++i)
                       cairo_arc (cr, 0, 0, i % 2 ? .38 : .475, i * G_PI / 6,
                                  (i + 1) * G_PI / 6);
                     cairo_close_path (cr);
                     cairo_new_sub_path (cr);
                     cairo_arc (cr, 0, 0, .145, 0, 2 * G_PI);
                     cairo_stroke (cr);
                   } },
               { "tooltips",
                 N_ ("toggle tooltip visibility"),
                 _toggle_tooltips,
                 {},
                 { { GDK_KEY_t, GDK_SHIFT_MASK } } } },
  .settings
  = { { "import",
        N_ ("defaults for new photographs"),
        { &output, &ingest::recursive, &ingest::raw_only, &ingest::base,
          &ingest::folder, &ingest::keep_name, &ingest::filename, &ignore_jpeg,
          &metadata[0], &metadata[1], &metadata[2], &metadata[3] } },
      { "processing",
        N_ ("processing"),
        { &workflow_choice, &per_camera, &allow_editing_crop,
          &warp_interpolator, &scaling_interpolator, &device, &tile, &work,
          &cache },
        _apply_processing },
      { "display",
        N_ ("display"),
        { &monitor_source, &monitor_icc, &monitor, &intent, &bpc, &peak },
        _apply_display },
      { "interface",
        N_ ("interface"),
        { &colors, &compact, &icons, &rounded, &highlight, &focused, &expanded,
          &stylesheet, &tooltips, &show_splash_screen, &show_welcome_screen },
        _apply_interface } }
};
}
}
