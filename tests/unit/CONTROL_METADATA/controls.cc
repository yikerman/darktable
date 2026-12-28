/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/denoiseprofile/settings.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/presets.hpp"
#include "ui/libs/module_layouts.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <glib/gi18n.h>
#include <source_location>
#include <utility>

using namespace dt;
using cases::check;

static void
_send (const std::string &input)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + input).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", input.c_str ());
}

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("input timed out at %u", site.line ());
}

static void
_check_menu (panel_stack &panels, instance_id id, guint index,
             const char *caption)
{
  auto *popup = panels.menu (id);
  auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
  g_autofree char *label = nullptr;
  if (!g_menu_model_get_item_attribute (model, index, G_MENU_ATTRIBUTE_LABEL,
                                        "s", &label)
      || std::string_view (label) != caption
      || !cases::activate_preset (popup, caption))
    g_error ("missing preset %s", caption);
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  g_log_set_writer_func (dt::cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "source";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  const auto values = [&] { return editor.current ()->stack.front ().params; };
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_decorated (window, false);
  gtk_window_set_title (window, "dt-metadata");
  gtk_window_set_default_size (window, 220, 440);
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  auto start = defaults ("colorize");
  start.fields.at ("hue") = .1234567f;
  start.fields.at ("saturation") = .8765432f;
  actions.send (editor.id (), add_instance{ { id, start, false } });
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    panels.focus (id);
    auto *slider = panels.control (id);
    auto *track = bauhaus::track (slider);
    auto *sat = gtk_widget_get_next_sibling (slider);
    gtk_test_widget_wait_for_draw (track);
    _send ("search --onlyvisible --name ^dt-metadata$ windowfocus --sync");
    _wait ([&] { return gtk_window_is_active (window); });
    const auto typed = [&] (GtkWidget *field, const std::string &keys)
      {
        if (!gtk_widget_grab_focus (bauhaus::track (field)))
          g_error ("no focus");
        _send ("key Return");
        _wait ([&] { return editor.dragging ().has_value (); });
        _send ("key " + keys);
        _wait ([&] { return !editor.dragging (); });
      };
    const auto disabled = editor.current ();
    typed (slider, "3 Escape");
    if (editor.current () != disabled || disabled->stack.front ().enabled)
      return 1;
    auto expected = start;
    typed (slider, "1 2 3 comma 2 5 Return");
    expected.fields.at ("hue") = float (123.25 / 360.);
    if (values () != expected || !editor.current ()->stack.front ().enabled)
      return 2;
    actions.send (editor.id (), undo{});
    check (editor.current () == disabled);
    actions.send (editor.id (), redo{});
    typed (sat, "7 8 Return");
    expected.fields.at ("saturation") = .78f;
    if (values () != expected || !image->document.save (store, events)
        || *document_session::open (store, version).editor.current ()
               != *editor.current ())
      return 3;
    typed (slider, "9 0 0 Return");
    if (values ().get ("hue") != 1)
      return 4;
    const operation_shortcut key{ GDK_KEY_h,  GDK_ALT_MASK, id,
                                  "colorize", "hue",        1 };
    if (!activate_shortcut ({ &key, 1 }, key.key, key.modifiers, editor,
                            actions)
        || values ().get ("hue") != float (5. / 360))
      return 5;
    actions.send (editor.id (), set_enabled{ id, false });
    const auto before = editor.current ();
    graphene_rect_t r;
    if (!gtk_widget_compute_bounds (track, GTK_WIDGET (window), &r))
      return 6;
    const int scale = gtk_widget_get_scale_factor (track);
    const int x = scale * (r.origin.x + r.size.width / 2);
    const int y = scale * (r.origin.y + r.size.height / 2);
    const auto drag = [&] (int distance)
      {
        return std::format ("search --onlyvisible --name ^dt-metadata$ "
                            "mousemove --window %1 {} "
                            "{} mousedown 1 mousemove_relative {} 0",
                            x - distance, y, distance);
      };
    _send (drag (65));
    _wait (
        [&]
          {
            return editor.dragging ()
                   && editor.current ()->stack.front ().enabled;
          });
    check (editor.accepted () == before);
    _send ("key Escape mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    check (editor.current () == before);
    _send (drag (30) + " mouseup 1");
    _wait ([&] { return !editor.dragging () && editor.current () != before; });
    if (!editor.current ()->stack.front ().enabled
        || std::abs (values ().get ("hue") - .5f) > .005
        || actions.send (editor.id (), undo{}) != action_result::changed
        || before != editor.current ())
      return 7;
  }
  const auto soft = field_limits (slider_spec ("bilateral", "red"));
  const bauhaus::limits coarse{ 0, 1, 0, 0, 1 };
  if (soft.increment (soft.soft_min, soft.soft_max) != .001
      || coarse.stepped (0, 1, 0, 1) != .1)
    return 8;

  {
    auto endpoint = defaults ("sigmoid");
    endpoint.fields.at ("black") = .15f;
    actions.send (editor.id (), delete_instance{ id });
    actions.send (editor.id (), add_instance{ { id, endpoint } });
    auto panel = field_panel ({ editor, actions, events, {} }, id);
    auto hold = gtk::hold (panel.widget);
    auto *black = field_control (panel, "black");
    auto *spin = bauhaus::entry (black);
    if (gtk_spin_button_get_value (spin) != 15 || values () != endpoint)
      return 13;
    bauhaus::reset (black);
    if (values () != defaults ("sigmoid"))
      return 14;
    actions.send (editor.id (), undo{});
    panel.refresh (editor.current ()->stack.front ());
    if (gtk_spin_button_get_value (spin) != 15 || values () != endpoint)
      return 15;
    panel.unbind ();
  }

  std::array matching{ menu_action{ "Zulu|copy", [] {}, true },
                       menu_action{ "alpha|copy", [] {}, true } };
  prepare_presets (matching);
  check (matching.front ().path == std::vector<std::string>{ "alpha" }
         && matching.front ().selected == true
         && matching.back ().selected == false);

  auto custom = defaults ("lowpass");
  custom.fields.at ("radius") = 77.f;
  save_preset (store, "local contrast mask", { custom, { "radius" } });
  save_preset (store, "personal|archive|local contrast mask",
               { custom, { "radius" } });
  settings_store settings (paths.home / "settings");
  module_layouts layouts (store, settings);
  gtk::owned<GtkPopover> stale;
  for (const auto *name : { "splittoning", "lowpass" })
    {
      std::optional<valid_edit> preview;
      actions.send (editor.id (), delete_instance{ id });
      actions.send (editor.id (), add_instance{ { id, defaults (name) } });
      panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                          [&] (valid_edit next)
                            { preview = std::move (next); }, {}, {}, {}, {},
                          { .preferences = &settings, .layouts = &layouts });
      check (panels.focus (id));
      gtk_test_widget_wait_for_draw (panels.control (id));
      const auto before = editor.current ();
      const auto choose = [&] (const char *caption)
        { return cases::activate_preset (panels.menu (id), caption); };
      if (name == std::string_view ("splittoning"))
        check (!choose ("manage presets..."));
      check (!choose ("reset"));
      auto presets = operation (name).presets;
      std::ranges::stable_sort (presets,
                                [] (const auto &a, const auto &b)
                                  {
                                    g_autofree char *left
                                        = g_utf8_casefold (_ (a.label), -1);
                                    g_autofree char *right
                                        = g_utf8_casefold (_ (b.label), -1);
                                    return g_utf8_collate (left, right) < 0;
                                  });
      for (guint index = 0; index < presets.size (); ++index)
        {
          const auto &p = presets[index];
          _check_menu (panels, id, index,
                       name == std::string_view ("lowpass")
                           ? "local contrast mask (built-in)"
                           : _ (p.label));
          if (values () != preset (name, p)
              || actions.send (editor.id (), undo{}) != action_result::changed
              || editor.current () != before)
            return 9;
        }
      if (name == std::string_view ("splittoning"))
        {
          constexpr auto hidden = "archive|filtered";
          const auto &preset = presets.back ();
          const auto saved = read_document (store, version);
          save_preset (store, hidden,
                       builtin_preset (operation (name), preset), {},
                       { .matching_only = true,
                         .conditions = { { "make", "Nikon" } } });
          auto *popup = panels.menu (id);
          auto *receiver = gtk_widget_get_parent (GTK_WIDGET (popup));
          const auto next_menu = [&]
            {
              auto *menu = gtk_widget_get_last_child (receiver);
              check (GTK_IS_POPOVER_MENU (menu));
              return GTK_POPOVER (menu);
            };
          check (!cases::activate_preset (popup, hidden)
                 && cases::activate_preset (popup, "manage presets...")
                 && cases::activate_preset (next_menu (), hidden)
                 && cases::activate_preset (next_menu (), "preview"));
          check (preview
                 && find_instance (**preview, id)->params
                        == dt::preset (name, preset)
                 && editor.current () == before);
          const auto after = read_document (store, version);
          check (after.version.head == saved.version.head
                 && *after.root == *saved.root);
        }
      else
        {
          auto *popup = panels.menu (id);
          auto *model
              = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
          g_autoptr (GMenuModel) personal
              = g_menu_model_get_item_link (model, 1, G_MENU_LINK_SECTION);
          check (personal && g_menu_model_get_n_items (personal) == 2);
          g_autoptr (GMenuModel) branch
              = g_menu_model_get_item_link (personal, 1, G_MENU_LINK_SUBMENU);
          check (branch
                 && cases::activate_preset (
                     popup, "personal|archive|local contrast mask"));
          check (values () == custom
                 && editor.current ()->stack.front ().name
                        == "personal|archive|local contrast mask"
                 && actions.send (editor.id (), undo{})
                        == action_result::changed);
          check (cases::activate_preset (panels.menu (id),
                                         "local contrast mask"));
          if (values () != custom)
            return 10;
          const operation_shortcut hidden{ GDK_KEY_o, GDK_ALT_MASK, id,
                                           "lowpass", "order",      1 };
          if (activate_shortcut ({ &hidden, 1 }, hidden.key, hidden.modifiers,
                                 editor, actions))
            return 11;
          stale = gtk::hold (panels.menu (id));
        }
    }
  check (!cases::activate_preset (stale.get (),
                                  "local contrast mask (built-in)"));
  if (values () != custom)
    return 12;
  {
    actions.send (editor.id (), delete_instance{ id });
    actions.send (editor.id (),
                  add_instance{ { id, defaults ("satcurvergb") } });
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {}, {}, {}, {}, {}, { .preferences = &settings });
    panels.focus (id);
    gtk_test_widget_wait_for_draw (panels.control (id));
    check (cases::activate_preset (panels.menu (id), "gentle saturation"));
    check (values () != defaults ("satcurvergb"));
    check (cases::activate_preset (panels.menu (id), "neutral (default)"));
    check (values () == defaults ("satcurvergb")
           && editor.current ()->stack.front ().name == "neutral");
    std::vector<std::string> keys;
    for (const auto &[key, value] : values ().fields)
      keys.push_back (key);
    save_preset (store, "personal|copy",
                 capture_preset (editor.current (), id, keys, true));
    settings.set (builtins_first, false);
    auto *popup = panels.menu (id);
    check (!cases::activate_preset (popup, "edit this preset...")
           && cases::activate_preset (popup, "personal|copy (default)"));
    check (editor.current ()->stack.front ().name == "personal|copy");
  }
  input_facts facts{};
  facts.make = "Canon";
  facts.model = "EOS-1Ds";
  facts.iso = 200;
  auto pixels = image_buffer::allocate (
      { 0, 0, 8, 8 }, { color_model::rgb, channel_role::alpha });
  const auto source
      = std::make_shared<decoded_image> (source_id{}, facts, pixels);
  for (const auto name :
       { "bilateral", "exposure", "satcurvergb", "denoiseprofile" })
    {
      actions.send (editor.id (), delete_instance{ id });
      const std::string_view op = name;
      const auto params = defaults (name);
      check (actions.send (editor.id (), add_instance{ { id, params, false } })
             == action_result::changed);
      const auto disabled = editor.current ();
      panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                          {}, {}, {}, source);
      check (panels.focus (id));
      gtk_test_widget_wait_for_draw (panels.control (id));
      check (editor.current () == disabled);
      if (op == "bilateral")
        {
          auto *red = bauhaus::entry (panels.field (id, "red"));
          gtk_spin_button_set_value (red, .75);
          check (values ().get ("red") == .75f
                 && gtk_spin_button_get_value (red) == .75);
        }
      else if (op == "exposure")
        {
          check (actions.send (editor.id (),
                               set_exposure{ id, exposure_field::ev, 0 })
                     == action_result::unchanged
                 && editor.current () == disabled);
          const exposure_shortcut step{
            GDK_KEY_e, {}, { id, exposure_field::ev }, 1
          };
          check (
              activate_shortcut ({ &step, 1 }, step.key, {}, editor, actions));
          check (values ().get ("ev") == .05f
                 && gtk_spin_button_get_value (
                        bauhaus::entry (panels.control (id)))
                        == .05f);
        }
      else
        {
          auto *chooser = GTK_DROP_DOWN (panels.control (id));
          if (op == "satcurvergb")
            {
              gtk_drop_down_set_selected (chooser, 0);
              check (values ().get<std::int32_t> ("formula") == 0);
            }
          else
            {
              gtk_drop_down_set_selected (chooser, 2);
              check (values ().as<ops::denoiseprofile_settings> ().profile
                     == ops::noise_profiles (facts)[1].noise);
            }
        }
      check (editor.current ()->stack.front ().enabled && values () != params);
      actions.send (editor.id (), undo{});
      check (editor.current () == disabled);
      if (op == "satcurvergb")
        {
          auto *row = gtk_widget_get_parent (panels.control (id));
          auto *section = GTK_EXPANDER (gtk_widget_get_next_sibling (row));
          gtk_expander_set_expanded (section, true);
          auto *filter = GTK_CHECK_BUTTON (
              gtk_widget_get_first_child (gtk_expander_get_child (section)));
          gtk_check_button_set_active (filter, true);
          check (editor.current ()->stack.front ().enabled
                 && values ().get<bool> ("use_guided_filter"));
          actions.send (editor.id (), undo{});
          check (editor.current () == disabled
                 && !gtk_check_button_get_active (filter));
        }
      if (op == "bilateral")
        {
          check (panels.reset (id) && editor.current ()->stack.front ().enabled
                 && values () == params);
          actions.send (editor.id (), undo{});
          check (editor.current () == disabled);
        }
    }
  settings_store preferences (paths.home / "workflows");
  for (const auto &[choice, mapper] :
       { std::pair{ pixel_workflow::filmic, std::string_view ("filmicrgb") },
         { pixel_workflow::sigmoid, "sigmoid" },
         { pixel_workflow::agx, "agx" },
         { pixel_workflow::spektrafilm, "spektrafilm" },
         { pixel_workflow::display, "" },
         { pixel_workflow::none, "" } })
    {
      preferences.set (workflow_choice, int (choice));
      set_workflow (store, choice);
      for (const std::string_view name :
           { "filmicrgb", "agx", "sigmoid", "spektrafilm", "exposure",
             "channelmixerrgb", "basecurve" })
        {
          actions.send (editor.id (), delete_instance{ id });
          auto params = defaults (name);
          if (name == "filmicrgb")
            params.fields.at ("white_point_source") = 6.f;
          check (actions.send (editor.id (),
                               add_instance{ { id, params, false } })
                 == action_result::changed);
          const auto before = editor.current ();
          panel_stack panels (host, store, image, events, {}, 0,
                              editor_panels (), {}, {}, {}, {}, {},
                              { .preferences = &preferences });
          check (panels.focus (id));
          gtk_test_widget_wait_for_draw (GTK_WIDGET (host));
          auto *menu = panels.menu (id);
          check (
              menu && !cases::activate_preset (menu, "scene-referred default")
              && !cases::activate_preset (menu, "display-referred default"));
          const bool scene = cases::activate_preset (
              menu, "scene-referred default (default)");
          check (scene
                 == (!mapper.empty ()
                     && (name == mapper || name == "exposure"
                         || name == "channelmixerrgb")));
          const bool display = !scene
                               && cases::activate_preset (
                                   menu, "display-referred default (default)");
          check (
              display
              == (choice == pixel_workflow::display && name == "basecurve"));
          if (scene || display)
            {
              check (editor.current ()->stack.front ().enabled
                     && values () == defaults (name));
              check (actions.send (editor.id (), undo{})
                     == action_result::changed);
            }
          check (editor.current () == before);
        }
    }
  gtk_window_destroy (window);
}
