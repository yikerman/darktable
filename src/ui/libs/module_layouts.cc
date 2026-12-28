/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/module_layouts.hpp"
#include "catalog/catalog_facts.h"
#include "ui/gui/desktop/input.h"
#include "ui/gui/presets.hpp"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/modulegroups_menu.hpp"
#include "ui/panels/color_boundary.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <numbers>
#include <ranges>

namespace dt
{
namespace
{
constexpr auto fallback = N_ ("workflow: scene-referred");
constexpr auto darkroom_group = "plugins/darkroom";
constexpr auto layout_key = "modulegroups_preset";
const setting<int> selected_group{ darkroom_group,           "groups",
                                   N_ ("module group"),      2,
                                   int (module_view::quick), INT_MAX };

const setting<int> dialog_width{
  "ui_last", "modulegroups_dialog_width", N_ ("width"), 1100, 1, INT_MAX
};
const setting<int> dialog_height{
  "ui_last", "modulegroups_dialog_height", N_ ("height"), 700, 1, INT_MAX
};

struct special_control
{
  const char *operation, *key, *label;
};

constexpr auto special = std::to_array<special_control> (
    { { "agx", "auto_tune", N_ ("auto tune levels") },
      { "colorequal", "page", N_ ("page") },
      { "colorequal", "graph", N_ ("graph") },
      { "toneequal", "graph", N_ ("graph") },
      { "spektrafilm", "film", N_ ("film stock") },
      { "spektrafilm", "paper", N_ ("print paper") } });

const char *
_label (std::string_view name)
{
  if (auto *spec = find_operation (name))
    return _ (spec->label);
  for (auto *panel : { &input_colors, &output_colors })
    if (panel->name == name)
      return _ (panel->label);
  return nullptr;
}

bool
_contains (const char *text, const char *folded)
{
  if (!text)
    return false;
  g_autofree char *haystack = g_utf8_casefold (text, -1);
  return std::string_view (haystack).contains (folded);
}

std::string
_mapper (pixel_workflow workflow)
{
  for (auto *spec : operations ())
    if (spec->workflow == workflow)
      return spec->name;
  return {};
}

bool
_scene (pixel_workflow workflow)
{
  return workflow != pixel_workflow::display
         && workflow != pixel_workflow::none;
}

std::vector<quick_control>
_controls (pixel_workflow workflow, bool scene)
{
  std::vector<quick_control> result;
  if (scene)
    switch (workflow)
      {
      case pixel_workflow::sigmoid:
        result = { { "sigmoid", "contrast" }, { "sigmoid", "skew" } };
        break;
      case pixel_workflow::filmic:
        result = { { "filmicrgb", "white_point_source" },
                   { "filmicrgb", "black_point_source" },
                   { "filmicrgb", "contrast" } };
        break;
      case pixel_workflow::agx:
        result = { { "agx", "auto_tune" },
                   { "agx", "curve_contrast_around_pivot" },
                   { "agx", "curve_shoulder_power" },
                   { "agx", "curve_toe_power" },
                   { "agx", "look_saturation" },
                   { "agx", "look_original_hue_mix_ratio" } };
        break;
      case pixel_workflow::spektrafilm:
        result = { { "spektrafilm", "film" }, { "spektrafilm", "paper" } };
        break;
      case pixel_workflow::display:
      case pixel_workflow::none:
        break;
      }
  result.insert (result.end (), { { "channelmixerrgb", "temperature" },
                                  { "channelmixerrgb", "tint" },
                                  { "colorequal", "page" },
                                  { "colorequal", "graph" },
                                  { "colorequal", "hue_shift" },
                                  { "exposure", "ev" } });
  if (!scene)
    result.push_back ({ "colorbalancergb", "contrast" });
  result.insert (result.end (), { { "colorbalancergb", "chroma_global" },
                                  { "colorbalancergb", "vibrance" },
                                  { "colorbalancergb", "saturation_global" },
                                  { "colorbalancergb", "brilliance_global" },
                                  { "ashift", "rotation" },
                                  { "denoiseprofile", "strength" },
                                  { "toneequal", "graph" },
                                  { "toneequal", "exposure_boost" },
                                  { "toneequal", "contrast_boost" },
                                  { "lens", "" } });
  result.push_back (scene ? quick_control{ "contrastntexture", "gain_fine" }
                          : quick_control{ "bilat", "detail" });
  return result;
}

module_layout
_minimal (pixel_workflow workflow)
{
  const bool scene = _scene (workflow);
  module_layout layout{
    .controls = _controls (workflow, scene),
    .groups = { { _ ("base"),
                  "basic",
                  { "exposure", "colorbalancergb",
                    scene ? _mapper (workflow) : "basecurve" } } }
  };
  if (scene)
    layout.controls.push_back ({ "colorbalancergb", "contrast" });
  return layout;
}

std::map<std::string, module_layout>
_defaults (pixel_workflow workflow)
{
  const bool scene = _scene (workflow);
  const auto controls = _controls (workflow, scene);
  module_group correct{ _ ("correct"),
                        "correct",
                        { "cacorrect", "cacorrectrgb", "denoiseprofile",
                          "hazeremoval", "hotpixels", "lens", "retouch",
                          "liquify", "rasterfile", "sharpen", "nlmeans" } };
  module_group base{ _ ("base"),
                     "basic",
                     { "toneequal", "crop", "ashift", "flip", "exposure",
                       "contrastntexture", "highlights" } };
  for (auto *spec : operations ())
    if (spec->workflow && _scene (*spec->workflow)
        && (workflow == pixel_workflow::none || workflow == spec->workflow))
      base.modules.insert (spec->name);
  std::map<std::string, module_layout> result{
    { _ ("modules: all"),
      { .controls = controls,
        .groups
        = { { _ ("base"),
              "basic",
              { "basecurve", "crop", "ashift", "colorreconstruct", "demosaic",
                "exposure", "flip", "highlights", "negadoctor", "rawprepare",
                "shadhi", "toneequal" } },
            { _ ("tone"),
              "tone",
              { "agx", "bilat", "contrastntexture", "filmicrgb", "rgbcurve",
                "rgblevels", "sigmoid", "spektrafilm", "tonecurve" } },
            { _ ("color"),
              "color",
              { "channelmixerrgb", "colorbalancergb", "colorchecker",
                "colorcontrast", "colorcorrection", input_color_panel,
                output_color_panel, "colorzones", "colorequal",
                "colorharmonizer", "lut3d", "monochrome", "primaries",
                "satcurvergb", "velvia" } },
            { _ ("correct"),
              "correct",
              { "atrous", "bilateral", "cacorrect", "cacorrectrgb",
                "denoiseprofile", "dither", "hazeremoval", "hotpixels", "lens",
                "liquify", "nlmeans", "rasterfile", "rawdenoise", "retouch",
                "scalepixels", "sharpen" } },
            { _ ("effect"),
              "effect",
              { "bloom", "borders", "colorize", "colormapping",
                "enlargecanvas", "graduatednd", "grain", "highpass",
                "lowlight", "lowpass", "overlay", "soften", "splittoning",
                "vignette", "watermark", "censorize", "blurs",
                "diffuse" } } } } },
    { _ ("workflow: beginner"),
      { .controls = controls,
        .groups = { { _ ("base"),
                      "basic",
                      { "ashift", scene ? "sigmoid" : "basecurve", "crop",
                        "denoiseprofile", "exposure", "flip", "lens" } },
                    { _ ("grading"),
                      "grading",
                      { "channelmixerrgb", "colorequal", "graduatednd",
                        "rgbcurve", "rgblevels", "splittoning" } },
                    { _ ("effects"),
                      "effect",
                      { "borders", "monochrome", "retouch", "sharpen",
                        "vignette", "watermark" } } } } },
    { _ ("workflow: display-referred"),
      { .controls = _controls (workflow, false),
        .groups
        = { { _ ("base"),
              "basic",
              { "basecurve", "toneequal", "crop", "ashift", "flip", "exposure",
                "rgbcurve", "rgblevels", "bilat", "shadhi", "highlights" } },
            { _ ("color"),
              "color",
              { "channelmixerrgb", "colorbalancergb", "colorcorrection",
                "colorzones", "monochrome", "velvia" } },
            correct,
            { _ ("effect"),
              "effect",
              { "borders", "enlargecanvas", "colorize", "graduatednd", "grain",
                "overlay", "splittoning", "vignette", "watermark",
                "censorize" } } } } },
    { _ (fallback),
      { .controls = _controls (workflow, true),
        .groups = { base,
                    { _ ("color"),
                      "color",
                      { "channelmixerrgb", "colorbalancergb", "colorequal",
                        "colorharmonizer", "primaries", "satcurvergb" } },
                    correct,
                    { _ ("effect"),
                      "effect",
                      { "atrous", "borders", "enlargecanvas", "graduatednd",
                        "grain", "overlay", "vignette", "watermark",
                        "censorize", "blurs", "diffuse" } } } } },
    { _ ("search only"), { .quick = false } }
  };
  for (auto &[name, layout] : result)
    for (auto &group : layout.groups)
      std::erase_if (group.modules,
                     [] (const auto &id) { return !_label (id); });
  return result;
}
}

const char *
quick_control::label () const
{
  if (!find_operation (operation))
    return nullptr;
  if (key.empty ())
    return _ ("on-off");
  if (auto *field = shortcuts::field ({ key, operation }))
    return _ (field->label);
  for (auto &item : special)
    if (operation == item.operation && key == item.key)
      return _ (item.label);
  return nullptr;
}

bool
module_layout::visible (module_tab tab, std::string_view operation,
                        bool enabled, bool in_history,
                        const std::string &query,
                        const std::string &instance_name) const
{
  if (!query.empty ())
    {
      g_autofree char *text = g_utf8_casefold (query.c_str (), -1);
      const auto *spec = find_operation (operation);
      return _contains (_label (operation), text)
             || (spec && spec->aliases && _contains (_ (spec->aliases), text))
             || _contains (instance_name.c_str (), text);
    }
  if (auto *index = std::get_if<std::size_t> (&tab))
    return groups.at (*index).modules.contains (operation);
  switch (std::get<module_view> (tab))
    {
    case module_view::all:
      return enabled
             || std::ranges::any_of (
                 groups, [&] (const module_group &group)
                   { return group.modules.contains (operation); });
    case module_view::active:
      return history ? in_history : enabled;
    case module_view::quick:
      return false;
    }
  std::unreachable ();
}

namespace
{
std::string
_write (const std::string &name, const module_layout &layout)
{
  GVariantBuilder controls, groups, conditions;
  g_variant_builder_init (&controls, G_VARIANT_TYPE ("a(ss)"));
  for (auto &[operation, key] : layout.controls)
    g_variant_builder_add (&controls, "(ss)", operation.c_str (),
                           key.c_str ());
  g_variant_builder_init (&groups, G_VARIANT_TYPE ("a(ssas)"));
  for (auto &group : layout.groups)
    {
      GVariantBuilder members;
      g_variant_builder_init (&members, G_VARIANT_TYPE ("as"));
      for (auto &operation : group.modules)
        g_variant_builder_add (&members, "s", operation.c_str ());
      g_variant_builder_add (&groups, "(ssas)", group.name.c_str (),
                             group.icon.c_str (), &members);
    }
  g_variant_builder_init (&conditions, G_VARIANT_TYPE ("a(smsmdmd)"));
  for (auto &c : layout.conditions)
    g_variant_builder_add (&conditions, "(smsmdmd)", c.key.c_str (),
                           c.pattern ? c.pattern->c_str () : nullptr,
                           c.low.has_value (), c.low.value_or (0),
                           c.high.has_value (), c.high.value_or (0));
  g_autoptr (GVariant) value = g_variant_ref_sink (
      g_variant_new ("(sbbba(ss)a(ssas)ba(smsmdmd))", name.c_str (),
                     layout.search, layout.quick, layout.history, &controls,
                     &groups, layout.automatic, &conditions));
  g_autofree char *text = g_variant_print (value, false);
  return text;
}

void
_check (const module_layout &layout)
{
  if (!layout.search && !layout.quick && layout.groups.empty ())
    throw std::invalid_argument (
        _ ("select at least one module group or search"));
  std::set<std::pair<std::string_view, std::string_view>> seen;
  for (const auto &[operation, key] : layout.controls)
    if (operation.empty () || !seen.emplace (operation, key).second)
      throw std::invalid_argument (_ ("invalid quick access control"));
  for (auto &condition : layout.conditions)
    check_preset_condition (condition);
}

std::pair<std::string, module_layout>
_read (const std::string &text)
{
  g_autoptr (GVariant) data
      = g_variant_parse (G_VARIANT_TYPE ("(sbbba(ss)a(ssas)ba(smsmdmd))"),
                         text.c_str (), nullptr, nullptr, nullptr);
  if (!data || text.contains ('\0'))
    throw std::invalid_argument (_ ("invalid module layout"));
  const char *name, *operation, *key;
  int search, quick, history, automatic;
  g_autoptr (GVariantIter) controls = nullptr;
  g_autoptr (GVariantIter) groups = nullptr;
  g_autoptr (GVariantIter) conditions = nullptr;
  g_variant_get (data, "(&sbbba(ss)a(ssas)ba(smsmdmd))", &name, &search,
                 &quick, &history, &controls, &groups, &automatic,
                 &conditions);
  module_layout layout{ .search = bool (search),
                        .quick = bool (quick),
                        .history = bool (history),
                        .automatic = bool (automatic) };
  while (g_variant_iter_next (controls, "(&s&s)", &operation, &key))
    layout.controls.emplace_back (operation, key);
  const char *caption, *icon;
  GVariantIter *members;
  while (g_variant_iter_next (groups, "(&s&sas)", &caption, &icon, &members))
    {
      g_autoptr (GVariantIter) owned = members;
      auto &group = layout.groups.emplace_back (caption, icon);
      while (g_variant_iter_next (owned, "&s", &operation))
        group.modules.emplace (operation);
    }
  const char *pattern;
  int has_low, has_high;
  double low, high;
  while (g_variant_iter_next (conditions, "(&sm&smdmd)", &key, &pattern,
                              &has_low, &low, &has_high, &high))
    {
      auto &condition = layout.conditions.emplace_back (key);
      if (pattern)
        condition.pattern = pattern;
      if (has_low)
        condition.low = low;
      if (has_high)
        condition.high = high;
    }
  _check (layout);
  return { name, std::move (layout) };
}
}

module_layouts::module_layouts (catalog_store &store, settings_store &settings)
    : store (store), settings (settings)
{
  refresh_workflow ();
  for (auto &[name, text] : saved_settings (store, kind))
    if (!shipped.contains (name))
      layouts.emplace (name, _read (text).second);
  current = settings.text (darkroom_group, layout_key);
  if (!layouts.contains (current))
    current = _ (fallback);
}

void
module_layouts::refresh_workflow ()
{
  workflow = pixel_workflow (settings.get (workflow_choice));
  for (auto &[name, layout] : _defaults (workflow))
    {
      shipped.insert_or_assign (name, _write (name, layout));
      layouts.insert_or_assign (name, std::move (layout));
    }
}

std::string
module_layouts::capture () const
{
  return _write (current, active ());
}

void
module_layouts::apply (const std::string &value)
{
  select (_read (value).first);
}

void
module_layouts::select (const std::string &name)
{
  if (!layouts.contains (name))
    throw std::invalid_argument (_ ("unknown module layout"));
  current = name;
  settings.set_text (darkroom_group, layout_key, name);
}

module_tab
module_layouts::tab () const
{
  const auto &layout = active ();
  if (layout.search && layout.groups.empty ())
    return module_view::active;
  const int value = settings.get (selected_group);
  if (value == int (module_view::quick) && layout.quick)
    return module_view::quick;
  if (value == int (module_view::all))
    return module_view::all;
  if (value > 0 && std::size_t (value) <= layout.groups.size ())
    return std::size_t (value - 1);
  return module_view::active;
}

void
module_layouts::show (module_tab tab)
{
  if (auto *index = std::get_if<std::size_t> (&tab))
    {
      pre (*index < active ().groups.size ());
      settings.set (selected_group, int (*index + 1));
    }
  else
    settings.set (selected_group, int (std::get<module_view> (tab)));
}

void
module_layouts::auto_apply (const metadata_fields &facts)
{
  for (auto &[name, layout] : layouts | std::views::reverse)
    if (layout.automatic && matches_preset (layout.conditions, facts))
      {
        select (name);
        return;
      }
}

void
module_layouts::save (const std::string &name, const module_layout &layout,
                      const std::string &replace)
{
  if (name.empty () || shipped.contains (name)
      || (name != replace && layouts.contains (name)))
    throw std::invalid_argument (
        _ ("a preset with this name already exists!"));
  _check (layout);
  catalog_write tx (store);
  save_setting (tx, kind, name, _write (name, layout));
  if (!replace.empty () && replace != name)
    save_setting (tx, kind, replace, std::nullopt);
  tx.commit ();
  layouts.insert_or_assign (name, layout);
  if (!replace.empty () && replace != name)
    {
      layouts.erase (replace);
      if (current == replace)
        select (name);
    }
}

void
module_layouts::modify (module_layout layout)
{
  const std::string name = _ ("last modified layout");
  layout.automatic = false;
  layout.conditions.clear ();
  save (name, layout, name);
  select (name);
}

void
module_layouts::erase (const std::string &name)
{
  save_setting (store, kind, name, std::nullopt);
  layouts.erase (name);
  if (current == name)
    select (_ (fallback));
}

painter
module_group_icon (const std::string &icon)
{
  return [icon] (const paint_context &p)
    {
      constexpr auto pi = std::numbers::pi;
      auto *cr = p.cr;
      const double side = std::min (p.width, p.height);
      cairo_translate (cr, (p.width - side) / 2, (p.height - side) / 2);
      cairo_scale (cr, side, side);
      cairo_set_line_width (cr, .045);
      if (icon == "quick")
        {
          double y = .2;
          for (auto x : { .7, .2, .55 })
            {
              cairo_move_to (cr, .1, y);
              cairo_line_to (cr, .9, y);
              cairo_stroke (cr);
              cairo_move_to (cr, x, y - .17);
              cairo_line_to (cr, x + .1, y + .09);
              cairo_line_to (cr, x - .1, y + .09);
              cairo_fill (cr);
              y += .32;
            }
          return;
        }
      if (icon == "active")
        {
          cairo_arc (cr, .5, .5, .4, -50 * pi / 180, 230 * pi / 180);
          cairo_move_to (cr, .5, .05);
          cairo_line_to (cr, .5, .4);
        }
      else if (icon == "correct")
        {
          cairo_arc (cr, .42, .5, .4, 0, pi);
          cairo_new_sub_path (cr);
          cairo_arc (cr, .58, .5, .4, pi, 2 * pi);
        }
      else if (icon != "favorites")
        cairo_arc (cr, .5, .5, .4, -pi, pi);
      cairo_stroke (cr);
      auto star = [cr] (double x, double y, double r)
        {
          for (int k = 0; k < 10; ++k)
            {
              const auto length = k % 2 ? r : r * .5;
              cairo_line_to (cr, x + length * std::sin (k * pi / 5),
                             y - length * std::cos (k * pi / 5));
            }
          cairo_close_path (cr);
          cairo_stroke (cr);
        };
      if (icon == "favorites")
        star (.5, .5, .45);
      else if (icon == "effect")
        {
          cairo_set_line_width (cr, .025);
          star (.62, .49, .19);
          star (.4, .68, .14);
          star (.35, .33, .12);
        }
      else if (icon == "technical")
        {
          cairo_arc (cr, .05, .5, .55, -.61, .61);
          cairo_arc (cr, .95, .5, .55, pi - .61, pi + .61);
          cairo_fill (cr);
          for (double y : { .3, .5, .7 })
            {
              cairo_move_to (cr, .3, y);
              cairo_line_to (cr, .5, y);
              cairo_line_to (cr, .8, .5);
              cairo_stroke (cr);
            }
        }
      else if (icon == "color" || icon == "grading" || icon == "tone")
        {
          auto *fill = cairo_pattern_create_linear (0, 0, 1, 0);
          if (icon == "tone")
            {
              cairo_pattern_add_color_stop_rgba (fill, 0, 1, 1, 1, 1);
              cairo_pattern_add_color_stop_rgba (fill, 1, 1, 1, 1, 0);
            }
          else
            {
              cairo_pattern_add_color_stop_rgba (fill, .1, 1, 0, 0, .6);
              cairo_pattern_add_color_stop_rgba (fill, .5, 0, 1, 0, .6);
              cairo_pattern_add_color_stop_rgba (fill, .9, 0, 0, 1, .6);
            }
          cairo_set_source (cr, fill);
          cairo_pattern_destroy (fill);
          cairo_arc (cr, .5, .5, .4, -pi, pi);
          cairo_fill (cr);
          if (icon == "grading")
            {
              fill = cairo_pattern_create_linear (0, 0, 0, 1);
              cairo_pattern_add_color_stop_rgba (fill, 0, 1, 1, 1, .6);
              cairo_pattern_add_color_stop_rgba (fill, 1, 0, 0, 0, .6);
              cairo_set_source (cr, fill);
              cairo_pattern_destroy (fill);
              cairo_arc (cr, .5, .5, .4, -pi, pi);
              cairo_fill (cr);
            }
        }
    };
}

namespace
{
GtkBox *
_box (GtkBox *parent, GtkOrientation orientation = GTK_ORIENTATION_HORIZONTAL,
      int spacing = 4)
{
  auto *box = gtk_box_new (orientation, spacing);
  if (parent)
    gtk_box_append (parent, box);
  return GTK_BOX (box);
}

std::vector<std::string>
_modules ()
{
  std::vector<std::string> modules{ input_color_panel, output_color_panel };
  for (auto *spec : operations ())
    modules.emplace_back (spec->name);

  return modules;
}

std::vector<quick_control>
_choices (const operation_spec &spec)
{
  std::vector<quick_control> result{ { spec.name, "" } };
  for (const auto &field : spec.fields)
    if (shortcuts::field ({ field.key, spec.name }))
      result.emplace_back (spec.name, field.key);
  for (auto &item : special)
    if (item.operation == std::string_view (spec.name))
      result.emplace_back (spec.name, item.key);
  return result;
}

void
_item (GMenu *menu, const char *label, const quick_control &control)
{
  g_autoptr (GMenuItem) item = g_menu_item_new (label, nullptr);
  g_menu_item_set_action_and_target (item, "layout.add", "(ss)",
                                     control.operation.c_str (),
                                     control.key.c_str ());
  g_menu_append_item (menu, item);
}

bool
_recommended (const quick_control &control)
{
  // the quick-access menu has a shorter list than the built-in layouts
  // (568e41788a src/libs/modulegroups.c:60-62)
  static const auto choices = std::to_array<quick_control> (
      { { "exposure", "ev" },
        { "channelmixerrgb", "temperature" },
        { "channelmixerrgb", "tint" },
        { "colorbalancergb", "contrast" },
        { "colorbalancergb", "vibrance" },
        { "colorbalancergb", "chroma_global" },
        { "colorbalancergb", "saturation_global" },
        { "ashift", "rotation" },
        { "denoiseprofile", "" },
        { "lens", "" },
        { "bilat", "" } });
  return std::ranges::contains (choices, control);
}

void
_populate (GtkPopoverMenu *popup, const module_layout &layout,
           const module_group *group, const module_layout &all,
           bool direct = false)
{
  g_autoptr (GMenu) remove = g_menu_new ();
  g_autoptr (GMenu) menu = g_menu_new ();
  g_autoptr (GMenu) choices = g_menu_new ();
  auto order = _modules ();
  std::ranges::sort (
      order, [] (const auto &a, const auto &b)
        { return g_utf8_collate (_label (a), _label (b)) < 0; });
  for (const auto &name : order)
    {
      const char *label = _label (name);
      if (group)
        {
          if (group->modules.contains (name))
            {
              if (direct)
                _item (remove, label, { name, "" });
              continue;
            }
          _item (choices, label, { name, "" });
          if (std::ranges::any_of (all.groups,
                                   [&] (const auto &g)
                                     {
                                       return g.name == group->name
                                              && g.modules.contains (name);
                                     }))
            _item (menu, label, { name, "" });
        }
      else if (auto *spec = find_operation (name))
        {
          g_autoptr (GMenu) fields = g_menu_new ();
          for (auto &control : _choices (*spec))
            {
              const bool selected
                  = std::ranges::contains (layout.controls, control);
              if (selected && !direct)
                continue;
              _item (fields, control.label (), control);
              if (selected
                  || (direct ? _recommended (control)
                             : std::ranges::contains (all.controls, control)))
                _item (
                    selected ? remove : menu,
                    (std::string (label) + " - " + control.label ()).c_str (),
                    control);
            }
          if (g_menu_model_get_n_items (G_MENU_MODEL (fields)))
            g_menu_append_submenu (choices, label, G_MENU_MODEL (fields));
        }
    }
  g_autoptr (GMenu) full = g_menu_new ();
  if (direct)
    {
      g_menu_append_section (full,
                             group ? _ ("remove module") : _ ("remove widget"),
                             G_MENU_MODEL (remove));
      g_menu_append_section (full, group ? _ ("add module") : _ ("add widget"),
                             G_MENU_MODEL (menu));
    }
  if (group || direct)
    g_menu_append_submenu (menu, _ ("all available modules"),
                           G_MENU_MODEL (choices));
  else
    g_menu_append_section (menu, nullptr, G_MENU_MODEL (choices));
  gtk_popover_menu_set_menu_model (popup, G_MENU_MODEL (direct ? full : menu));
}
}

void
module_group_menu (GtkWidget *button, module_layouts &layouts, module_tab tab,
                   std::function<void ()> changed,
                   std::string_view operation_name)
{
  auto *popup = popup_menu (button, {});
  g_autoptr (GSimpleActionGroup) actions = g_simple_action_group_new ();
  g_autoptr (GSimpleAction) toggle
      = g_simple_action_new ("add", G_VARIANT_TYPE ("(ss)"));
  gtk::on (toggle, "activate",
           [&layouts, tab, changed = std::move (changed)] (GSimpleAction *,
                                                           GVariant *value)
             {
               const char *name, *key;
               g_variant_get (value, "(&s&s)", &name, &key);
               auto next = layouts.active ();
               if (auto *index = std::get_if<std::size_t> (&tab))
                 {
                   auto &members = next.groups.at (*index).modules;
                   if (!members.erase (name))
                     members.emplace (name);
                 }
               else
                 {
                   const quick_control control{ name, key };
                   if (!std::erase (next.controls, control))
                     next.controls.push_back (control);
                 }
               layouts.modify (std::move (next));
               changed ();
             });
  g_action_map_add_action (G_ACTION_MAP (actions), G_ACTION (toggle));
  gtk_widget_insert_action_group (GTK_WIDGET (popup), "layout",
                                  G_ACTION_GROUP (actions));
  if (!operation_name.empty ())
    {
      g_autoptr (GMenu) menu = g_menu_new ();
      for (const auto &control : _choices (operation (operation_name)))
        _item (menu, control.label (), control);
      gtk_popover_menu_set_menu_model (GTK_POPOVER_MENU (popup),
                                       G_MENU_MODEL (menu));
      return;
    }
  const auto *index = std::get_if<std::size_t> (&tab);
  _populate (GTK_POPOVER_MENU (popup), layouts.active (),
             index ? &layouts.active ().groups.at (*index) : nullptr,
             layouts.entries ().at (_ ("modules: all")), true);
}

struct module_layouts::editor
{
  module_layouts &owner;
  std::function<void ()> changed;
  GtkWindow *window;
  std::string name = owner.current;
  module_layout draft = owner.active ();
  gtk::connections lifetime{}, links{};
  bool readonly = true;

  void
  commit ()
  {
    if (!readonly && draft != owner.layouts.at (name))
      {
        owner.save (name, draft, name);
        changed ();
      }
  }

  void
  load (const std::string &next)
  {
    name = next;
    draft = owner.layouts.at (name);
    render ();
  }

  enum class command
  {
    create,
    duplicate,
    rename
  };

  void
  prompt (command op)
  {
    auto *box = _box (nullptr, GTK_ORIENTATION_VERTICAL);
    gtk_box_append (box, gtk_label_new (_ ("new preset name:")));
    auto *entry = recipe_entry (box, _ ("new preset name"),
                                op == command::create      ? _ ("new")
                                : op == command::duplicate ? name + "_1"
                                                           : name);
    auto *dialog = GTK_WINDOW (recipe_dialog (
        GTK_WIDGET (window), _ ("rename preset"), box, _ ("rename"),
        [this, op, entry]
          {
            const std::string next = gtk_editable_get_text (entry);
            if (op == command::rename)
              owner.save (next, draft, name);
            else
              {
                commit ();
                auto copy = op == command::create ? _minimal (owner.workflow)
                                                  : draft;
                copy.automatic = false;
                copy.conditions.clear ();
                owner.save (next, copy);
              }
            load (next);
            changed ();
          }));
    gtk_window_set_default_size (dialog, 360, 160);
    auto *invalid
        = gtk_label_new (_ ("a preset with this name already exists!"));
    gtk_box_append (box, invalid);
    auto verify = [this, dialog, entry, invalid]
      {
        const char *text = gtk_editable_get_text (entry);
        const bool valid = *text && !owner.layouts.contains (text);
        gtk_widget_set_visible (invalid, !valid);
        gtk_widget_set_sensitive (gtk_window_get_default_widget (dialog),
                                  valid);
      };
    verify ();
    gtk::attach<gtk::connection> (dialog,
                                  gtk::connect (entry, "changed", verify));
    gtk_widget_grab_focus (GTK_WIDGET (entry));
    gtk_editable_select_region (entry, 0, -1);
  }

  void
  automatic ()
  {
    auto *box = _box (nullptr, GTK_ORIENTATION_VERTICAL);
    gtk_box_append (box, gtk_label_new (name.c_str ()));
    auto *apply = recipe_check (
        box, _ ("auto apply this preset to matching images"), draft.automatic);
    auto *rows = _box (box, GTK_ORIENTATION_VERTICAL);
    auto criteria = recipe_criteria (rows, draft.conditions);
    g_object_bind_property (apply, "active", rows, "visible",
                            G_BINDING_SYNC_CREATE);
    recipe_dialog (GTK_WIDGET (window), _ ("edit preset"), box, _ ("ok"),
                   [this, criteria, apply]
                     {
                       auto conditions = criteria ();
                       const bool automatic
                           = gtk_check_button_get_active (apply);
                       auto saved = owner.layouts.at (name);
                       saved.automatic = automatic;
                       saved.conditions = conditions;
                       owner.save (name, saved, name);
                       draft.automatic = automatic;
                       draft.conditions = std::move (conditions);
                       render ();
                       changed ();
                     });
  }

  GtkWidget *
  button (GtkBox *box, const char *text, std::function<void ()> action,
          const char *icon = nullptr)
  {
    auto *widget = icon ? gtk_button_new_from_icon_name (icon)
                        : gtk_button_new_with_label (text);
    if (icon)
      {
        gtk_button_set_has_frame (GTK_BUTTON (widget), false);
        gtk_widget_set_tooltip_text (widget, text);
        gtk_accessible_update_property (
            GTK_ACCESSIBLE (widget), GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
      }
    links.push_back (gtk::connect (widget, "clicked", std::move (action)));
    gtk_box_append (box, widget);
    return widget;
  }

  void
  choose_icon (GtkWidget *receiver, std::size_t i)
  {
    std::vector<menu_action> options;
    for (auto &[icon, label] :
         std::initializer_list<std::pair<const char *, const char *>>{
             { "basic", _ ("basic icon") },
             { "active", _ ("active icon") },
             { "color", _ ("color icon") },
             { "correct", _ ("correct icon") },
             { "effect", _ ("effect icon") },
             { "favorites", _ ("favorites icon") },
             { "tone", _ ("tone icon") },
             { "grading", _ ("grading icon") },
             { "technical", _ ("technical icon") } })
      options.push_back ({ label, [this, i, icon]
                             {
                               draft.groups[i].icon = icon;
                               render ();
                             } });
    popup_menu (receiver, std::move (options));
  }

  void
  column (GtkBox *line, std::optional<std::size_t> index)
  {
    auto *group = index ? &draft.groups[*index] : nullptr;
    auto *col = _box (line, GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_hexpand (GTK_WIDGET (col), true);
    auto *header = _box (col);
    auto *icon
        = icon_button (_ ("change group icon"),
                       module_group_icon (group ? group->icon : "quick"));
    gtk_button_set_has_frame (GTK_BUTTON (icon), false);
    gtk_widget_set_size_request (gtk_button_get_child (GTK_BUTTON (icon)), 28,
                                 28);
    gtk_box_append (header, icon);
    auto *entry = recipe_entry (header, _ ("group name"),
                                group ? group->name : _ ("quick access"));
    gtk_editable_set_width_chars (entry, 5);
    gtk_widget_set_sensitive (GTK_WIDGET (header), !readonly && group);
    if (!readonly && group)
      {
        const auto i = *index;
        links.push_back (gtk::connect (icon, "clicked", [this, icon, i]
                                         { choose_icon (icon, i); }));
        links.push_back (
            gtk::connect (entry, "changed", [group, entry]
                            { group->name = gtk_editable_get_text (entry); }));
        auto *remove = button (
            header, _ ("remove group"),
            [this, i]
              {
                draft.groups.erase (draft.groups.begin () + i);
                render ();
              },
            "window-close-symbolic");
        gtk_widget_set_sensitive (remove, draft.groups.size () > 1
                                              || draft.search || draft.quick);
      }
    if (!readonly)
      {
        auto *tools = _box (col);
        auto move = [this, index] (int delta)
          {
            std::swap (draft.groups[*index], draft.groups[*index + delta]);
            render ();
          };
        if (index)
          gtk_widget_set_sensitive (button (
                                        tools, _ ("move group left"),
                                        [move] { move (-1); },
                                        "go-previous-symbolic"),
                                    *index > 0);
        auto *add = gtk_menu_button_new ();
        gtk_menu_button_set_icon_name (GTK_MENU_BUTTON (add),
                                       "list-add-symbolic");
        gtk_menu_button_set_has_frame (GTK_MENU_BUTTON (add), false);
        gtk_widget_set_tooltip_text (add, group ? _ ("add module")
                                                : _ ("add widget"));
        g_autoptr (GMenu) menu = g_menu_new ();
        auto *popup = gtk_popover_menu_new_from_model (G_MENU_MODEL (menu));
        gtk_menu_button_set_popover (GTK_MENU_BUTTON (add), popup);
        links.push_back (gtk::connect (
            popup, "show",
            [this, group, popup]
              {
                _populate (GTK_POPOVER_MENU (popup), draft, group,
                           owner.layouts.at (_ ("modules: all")));
              }));
        gtk_widget_set_hexpand (add, true);
        gtk_widget_set_halign (add, GTK_ALIGN_CENTER);
        gtk_box_append (tools, add);
        g_autoptr (GSimpleActionGroup) actions = g_simple_action_group_new ();
        g_autoptr (GSimpleAction) action
            = g_simple_action_new ("add", G_VARIANT_TYPE ("(ss)"));
        links.push_back (
            gtk::connect (action, "activate",
                          [this, group] (GSimpleAction *, GVariant *value)
                            {
                              const char *op, *key;
                              g_variant_get (value, "(&s&s)", &op, &key);
                              if (group)
                                group->modules.emplace (op);
                              else
                                draft.controls.emplace_back (op, key);
                              render ();
                            }));
        g_action_map_add_action (G_ACTION_MAP (actions), G_ACTION (action));
        gtk_widget_insert_action_group (add, "layout",
                                        G_ACTION_GROUP (actions));
        if (index)
          gtk_widget_set_sensitive (button (
                                        tools, _ ("move group right"), [move]
                                          { move (1); }, "go-next-symbolic"),
                                    *index + 1 < draft.groups.size ());
      }
    auto *scroll = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand (scroll, true);
    gtk_box_append (col, scroll);
    auto *rows = _box (nullptr, GTK_ORIENTATION_VERTICAL, 2);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                   GTK_WIDGET (rows));
    auto row = [this, rows, group] (const quick_control &item,
                                    const std::string &text)
      {
        auto *box = _box (rows);
        gtk_widget_set_margin_start (GTK_WIDGET (box), 9);
        auto *label = gtk_label_new (text.c_str ());
        gtk_label_set_xalign (GTK_LABEL (label), 0);
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
        gtk_widget_set_tooltip_text (label, text.c_str ());
        gtk_widget_set_hexpand (label, true);
        gtk_widget_set_size_request (label, -1, group ? 30 : 48);
        gtk_box_append (box, label);
        if (!readonly)
          button (
              box, group ? _ ("remove this module") : _ ("remove this widget"),
              [this, group, item]
                {
                  if (group)
                    group->modules.erase (item.operation);
                  else
                    std::erase (draft.controls, item);
                  render ();
                },
              "window-close-symbolic");
      };
    auto order = _modules ();
    std::ranges::stable_sort (order, std::greater{},
                              [] (const auto &op)
                                {
                                  if (auto *spec = find_operation (op))
                                    return spec->order;
                                  // v50_order, src/common/iop_order.c:346,418
                                  // at 568e41788a
                                  return op == output_color_panel ? 70. : 28.;
                                });
    for (const auto &op : order)
      if (group)
        {
          if (group->modules.contains (op))
            row ({ op, "" }, _label (op));
        }
      else
        {
          for (auto &control : draft.controls)
            if (control.operation == op && control.label ())
              row (control,
                   std::string (_label (op)) + "\n    " + control.label ());
        }
  }

  void
  render ()
  {
    links.clear ();
    readonly = owner.shipped.contains (name);
    auto *body = _box (nullptr, GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class (GTK_WIDGET (body), "workspace");
    gtk_widget_set_margin_start (GTK_WIDGET (body), 15);
    gtk_widget_set_margin_end (GTK_WIDGET (body), 15);
    gtk_widget_set_margin_top (GTK_WIDGET (body), 10);
    gtk_widget_set_margin_bottom (GTK_WIDGET (body), 10);
    auto *top = _box (body);
    auto *left = _box (top, GTK_ORIENTATION_VERTICAL);
    auto *line = _box (left);
    gtk_box_append (line, gtk_label_new (_ ("preset: ")));
    auto *names = gtk_string_list_new (nullptr);
    unsigned selected = 0;
    for (bool builtin : { true, false })
      for (const auto &[title, layout] : owner.layouts)
        if (owner.shipped.contains (title) == builtin)
          {
            if (title == name)
              selected = g_list_model_get_n_items (G_LIST_MODEL (names));
            gtk_string_list_append (names, title.c_str ());
          }
    auto *dropdown
        = GTK_DROP_DOWN (gtk_drop_down_new (G_LIST_MODEL (names), nullptr));
    gtk_drop_down_set_selected (dropdown, selected);
    gtk_widget_set_hexpand (GTK_WIDGET (dropdown), true);
    gtk_box_append (line, GTK_WIDGET (dropdown));
    links.push_back (
        gtk::connect (dropdown, "notify::selected",
                      [this, dropdown, names, selected]
                        {
                          const std::string next = gtk_string_list_get_string (
                              names, gtk_drop_down_get_selected (dropdown));
                          if (next == name)
                            return;
                          try
                            {
                              commit ();
                            }
                          catch (...)
                            {
                              gtk_drop_down_set_selected (dropdown, selected);
                              throw;
                            }
                          load (next);
                        }));
    auto *buttons = _box (left);
    gtk_widget_set_sensitive (
        button (buttons, _ ("remove"),
                [this]
                  {
                    auto remove = [this]
                      {
                        owner.erase (name);
                        load (owner.shipped.begin ()->first);
                        changed ();
                      };
                    if (owner.settings.get (ask_delete_preset))
                      confirm (GTK_WIDGET (window), _ ("delete preset?"),
                               name.c_str (), remove);
                    else
                      remove ();
                  }),
        !readonly);
    button (buttons, _ ("duplicate"), [this] { prompt (command::duplicate); });
    gtk_widget_set_sensitive (
        button (buttons, _ ("rename"), [this] { prompt (command::rename); }),
        !readonly);
    button (buttons, _ ("new"), [this] { prompt (command::create); });

    auto *options = _box (top, GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_sensitive (GTK_WIDGET (options), !readonly);
    gtk_widget_set_hexpand (GTK_WIDGET (options), true);
    gtk_widget_set_halign (GTK_WIDGET (options), GTK_ALIGN_CENTER);
    auto check = [this, options] (const char *text, bool &value, bool enabled)
      {
        auto *option = recipe_check (options, text, value);
        gtk_widget_set_sensitive (GTK_WIDGET (option), enabled);
        links.push_back (
            gtk::connect (option, "toggled",
                          [this, option, &value]
                            {
                              value = gtk_check_button_get_active (option);
                              render ();
                            }));
      };
    check (_ ("show search line"), draft.search,
           draft.quick || !draft.groups.empty ());
    check (_ ("show quick access panel"), draft.quick,
           draft.search || !draft.groups.empty ());
    check (_ ("show all history modules in active group"), draft.history,
           true);
    auto *auto_box = _box (top);
    gtk_widget_set_valign (GTK_WIDGET (auto_box), GTK_ALIGN_START);
    gtk_widget_set_sensitive (
        GTK_WIDGET (recipe_check (auto_box, _ ("auto-apply this preset"),
                                  draft.automatic)),
        false);
    gtk_widget_set_sensitive (button (
                                  auto_box, _ ("edit preset"),
                                  [this] { automatic (); },
                                  "preferences-system-symbolic"),
                              !readonly);

    auto *title = _box (body);
    gtk_widget_set_halign (GTK_WIDGET (title), GTK_ALIGN_CENTER);
    auto *label = gtk_label_new (_ ("module groups"));
    gtk_widget_add_css_class (label, "heading");
    gtk_box_append (title, label);
    if (!readonly)
      button (
          title, _ ("add group"),
          [this]
            {
              draft.groups.push_back ({ _ ("new"), "basic" });
              render ();
            },
          "list-add-symbolic");
    auto *scroll = gtk_scrolled_window_new ();
    gtk_widget_set_vexpand (scroll, true);
    gtk_box_append (body, scroll);
    auto *groups = _box (nullptr, GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous (groups, true);
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                   GTK_WIDGET (groups));
    if (draft.quick)
      column (groups, {});
    for (std::size_t i = 0; i < draft.groups.size (); ++i)
      column (groups, i);
    if (readonly)
      gtk_box_append (body, gtk_label_new (_ (
                                "this is a built-in read-only preset. "
                                "duplicate it if you want to make changes")));
    else
      gtk_widget_set_halign (
          button (body, _ ("reset"), [this] { load (name); }), GTK_ALIGN_END);
    gtk_window_set_child (window, GTK_WIDGET (body));
  }
};

GtkWindow *
module_layouts::manage (GtkWidget *receiver, std::function<void ()> changed)
{
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto &state
      = gtk::attach<editor> (window, *this, std::move (changed), window);
  gtk_window_set_transient_for (window,
                                GTK_WINDOW (gtk_widget_get_root (receiver)));
  gtk_window_set_destroy_with_parent (window, true);
  gtk_window_set_modal (window, true);
  gtk_window_set_title (window, _ ("manage module layouts"));
  gtk_window_set_default_size (window, settings.get (dialog_width),
                               settings.get (dialog_height));
  state.render ();
  state.lifetime.push_back (gtk::connect (
      window, "unmap",
      [&state]
        {
          state.links.clear ();
          state.lifetime.clear ();
          int width, height;
          gtk_window_get_default_size (state.window, &width, &height);
          if (width > 0 && height > 0)
            {
              state.owner.settings.set (dialog_width, width);
              state.owner.settings.set (dialog_height, height);
            }
        }));
  state.lifetime.push_back (gtk::connect (receiver, "unmap", [window]
                                            { gtk_window_destroy (window); }));
  state.lifetime.push_back (
      gtk::connect (window, "close-request",
                    [&state]
                      {
                        try
                          {
                            state.commit ();
                            return false;
                          }
                        catch (const std::exception &error)
                          {
                            ask (GTK_WIDGET (state.window), error.what (), {});
                            return true;
                          }
                      }));
  bind_input (GTK_WIDGET (window),
              { .key = [window] (guint key, GdkModifierType)
                  {
                    if (key != GDK_KEY_Escape)
                      return false;
                    gtk_window_close (window);
                    return true;
                  } });
  gtk_window_present (window);
  return window;
}
}
