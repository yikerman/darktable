/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/lowlight/settings.h"
#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/module_header.hpp"
#include "ui/gui/presets.hpp"
#include "ui/panels/color_boundary.hpp"

#include <format>
#include <ranges>
#include <sqlite3.h>

using namespace dt;
using namespace dt::cases;
using dt::ops::lowlight_settings;

static void
_steps ()
{
  preset_scroll a, b;
  constexpr auto ms = G_TIME_SPAN_MILLISECOND;
  check (a.step (3, -2, true, ms) == 3);
  check (!a.step (0, 0, true, 2 * ms));
  check (b.step (2, -2, true, 3 * ms) == -2);
  check (!a.step (0, -1, true, 250 * ms));
  check (a.step (0, -1, true, 251 * ms) == -1);
  check (a.step (1, 0, false, 252 * ms) == 1);
  check (a.step (0, -1, false, 253 * ms) == -1);
}

static GtkWidget *
_button (desktop &d, const auto &heading)
{
  auto *title = find (d.editor ()->page (panel_page::modules), heading);
  check (title && gtk_widget_get_mapped (title));
  auto *preset
      = find (gtk_widget_get_parent (title),
              [] (GtkWidget *w)
                {
                  const char *tip = gtk_widget_get_tooltip_text (w);
                  return tip && std::string_view (tip).starts_with ("presets");
                });
  check (preset && gtk_widget_get_mapped (preset));
  return preset;
}

static void
_pointer (desktop &d, GtkWidget *button, const char *action,
          bool settle = true)
{
  gtk_test_widget_wait_for_draw (button);
  auto *root = GTK_WIDGET (d.window ());
  graphene_rect_t rect;
  // the previous step may have scrolled this header out of view
  auto *view = gtk_widget_get_ancestor (button, GTK_TYPE_SCROLLED_WINDOW);
  auto *position
      = gtk_scrolled_window_get_vadjustment (GTK_SCROLLED_WINDOW (view));
  check (gtk_widget_compute_bounds (button, view, &rect));
  const auto top = gtk_adjustment_get_value (position) + rect.origin.y;
  gtk_adjustment_clamp_page (position, top, top + rect.size.height);
  gtk_test_widget_wait_for_draw (button);
  check (gtk_widget_compute_bounds (button, root, &rect));
  const auto x = rect.origin.x + rect.size.width / 2;
  const auto y = rect.origin.y + rect.size.height / 2;
  auto *hit = gtk_widget_pick (root, x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == button || gtk_widget_is_ancestor (hit, button)));
  const int scale = gtk_widget_get_scale_factor (button);
  send (std::format ("windowfocus --sync mousemove --window %1 {} {} {}",
                     int (scale * x), int (scale * y), action));
  run_for (.05);
  if (settle)
    wait ([&] { return !d.busy (); });
}

static void
_held (desktop &d, GtkWidget *button, const char *steps,
       const std::function<void ()> &interrupt = {},
       const std::function<void ()> &edit = {})
{
  auto &room = *d.editor ();
  auto photo = room.current ();
  if (photo->document.unsaved ())
    check (room.save ());
  wait ([&] { return !d.busy () && !photo->document.dirty (); });
  sqlite3 *lock;
  check (sqlite3_open (d.store ().file ().c_str (), &lock) == SQLITE_OK);
  // IMMEDIATE holds the editor's save open but allows a competing reader
  const auto begin = edit ? "BEGIN IMMEDIATE" : "BEGIN EXCLUSIVE";
  check (sqlite3_exec (lock, begin, nullptr, nullptr, nullptr) == SQLITE_OK);
  if (edit)
    {
      edit ();
      check (room.save ());
    }
  const auto before = photo->document.editor.current ();
  _pointer (d, button, steps, false);
  check (room.panels ()->loading_recipe ()
         && photo->document.editor.current () == before);
  bool tick = false;
  auto pulse = gtk::after (1, [&] { tick = true; });
  wait ([&] { return tick; }, .3);
  if (interrupt)
    interrupt ();
  check (sqlite3_exec (lock, "COMMIT", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  sqlite3_close (lock);
}

static GtkWidget *
_profile_button (desktop &d, const color_panel &panel)
{
  return _button (d,
                  [&panel] (GtkWidget *w)
                    {
                      return GTK_IS_TOGGLE_BUTTON (w)
                             && !g_strcmp0 (gtk_widget_get_tooltip_text (w),
                                            panel.label);
                    });
}

static GtkWidget *
_module_button (desktop &d, instance_id id)
{
  return _button (d,
                  [id] (GtkWidget *w)
                    {
                      auto *address = gtk::attached<field_address> (w);
                      return GTK_IS_TOGGLE_BUTTON (w) && address
                             && address->id == id && address->key.empty ();
                    });
}

static bool
_marked (GtkPopover *popup, const char *label)
{
  check (popup);
  wait_presets (popup);
  auto *menu = GTK_WIDGET (popup);
  gtk_test_widget_wait_for_draw (menu);
  auto *row = find (menu,
                    [label] (GtkWidget *w)
                      {
                        return GTK_IS_LABEL (w)
                               && !g_strcmp0 (
                                   label, gtk_label_get_text (GTK_LABEL (w)));
                      });
  check (row);
  return find (
      gtk_widget_get_parent (row), [] (GtkWidget *w)
        { return gtk_widget_get_state_flags (w) & GTK_STATE_FLAG_CHECKED; });
}

static void
_operation (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto photo = room.current ();
  auto &editor = photo->document.editor;
  const auto before = editor.current ();
  check (panels.toggle ("lowlight", {}));
  auto id = panels.focused ().value ();
  const auto button = [&] { return _module_button (d, id); };
  const auto wheel
      = [&] (const char *command) { _pointer (d, button (), command); };
  const auto read
      = [&] { return editor.control (id)->params.as<lowlight_settings> (); };
  check (!editor.control (id)->enabled && editor.current () == before);
  d.settings ().set (hide_builtins, true);
  wheel ("click 5");
  check (editor.current () == before && shortcut_feedback (d, "no presets"));
  d.settings ().set (hide_builtins, false);
  wheel ("click 5");
  const auto day = editor.current ();
  check (day != before && editor.control (id)->enabled
         && panels.focused () == id);
  check (editor.control (id)->name == "daylight"
         && read ().transition_y.front () == 1);
  check (shortcut_feedback (d, "preset 'daylight'"));
  wheel ("click 4");
  check (editor.current () == day && shortcut_feedback (d, "(first)"));
  wheel ("click 5");
  check (read ().blueness == 30 && read ().transition_y.front () == .6f);
  check (d.run ("undo") && editor.current () == day);
  check (d.run ("redo") && read ().blueness == 30);
  check (panels.focus (id));
  wheel ("click 6");
  check (read ().blueness == 0);
  wheel ("click 7");
  check (read ().blueness == 30);

  constexpr auto invert
      = "keydown Control_L Alt_L click 5 keyup Alt_L Control_L";
  const auto bright = editor.current ();
  wheel (invert);
  check (editor.current () == bright);
  d.settings ().set_text ("darkroom/ui", "sidebar_scroll_default", "true");
  d.panels ().configure ();
  wheel ("click 5");
  check (editor.current () == bright);
  wheel (invert);
  check (read ().blueness == 40);
  d.settings ().set_text ("darkroom/ui", "sidebar_scroll_default", "false");
  d.panels ().configure ();

  auto *preset = button ();
  _pointer (d, preset, "click 3");
  const auto menu = [&]
    {
      return find (
          preset, [] (GtkWidget *w)
            { return GTK_IS_POPOVER_MENU (w) && gtk_widget_get_mapped (w); });
    };
  wait (menu);
  check (activate_preset (GTK_POPOVER (menu ()), "twilight"));
  wait ([&] { return !menu (); });
  const auto end = editor.current ();
  check (read ().transition_y.front () == .07f);
  wheel ("click 5");
  check (editor.current () == end && shortcut_feedback (d, "(last)"));

  const auto add
      = [&] (const char *name, float value, const recipe_options &options = {})
    {
      save_preset (d.store (), name,
                   { lowlight_settings{ .blueness = value }, { "blueness" } },
                   {}, options);
    };
  add ("A", 20,
       { .matching_only = true,
         .conditions = { { "model", "other camera" } } });
  add ("amber|inside", 61);
  add ("Blue", 63);
  wheel ("click 5");
  check (read ().blueness == 61 && read ().transition_y.front () == .07f);
  check (editor.control (id)->name == "amber|inside");
  add ("Bay", 62);
  wheel ("click 5");
  check (read ().blueness == 62);
  d.settings ().set (hide_builtins, true);
  save_preset (d.store (), "Beach",
               { lowlight_settings{ .blueness = 17 }, { "blueness" }, false });
  wheel ("click 5");
  check (!editor.control (id)->enabled && read ().blueness == 17);
  auto *disabled = panels.menu (id);
  check (!_marked (disabled, "Beach")
         && !activate_preset (disabled, "edit this preset..."));
  gtk_popover_popdown (disabled);
  wheel ("click 5");
  check (editor.control (id)->enabled && read ().blueness == 63);
  wheel ("click 5");
  check (read ().blueness == 63 && shortcut_feedback (d, "(last)"));
  d.settings ().set (hide_builtins, false);
  d.settings ().set (builtins_first, false);
  wheel ("click 5");
  check (read ().transition_y.front () == 1);

  const auto first = id;
  const auto duplicate = checked (duplicate_instance (editor, first));
  check (photo->actions.send (editor.id (), duplicate.change)
         == action_result::changed);
  id = duplicate.id;
  check (panels.focus (id));
  const auto renamed
      = checked (rename_instance (*editor.current (), id, "proof"));
  check (photo->actions.send (editor.id (),
                              apply_revision{ editor.current (), renamed })
         == action_result::changed);
  wheel ("click 5");
  check (editor.control (id)->name == "proof" && read ().blueness == 30);
  check (editor.control (first)->params.as<lowlight_settings> ().blueness
         == 0);

  d.settings ().set (builtins_first, true);
  wheel ("click 4");
  const auto count = editor.selected ();
  _held (d, button (), "click 4 click 5 click 4 click 4 click 5 click 5");
  wait ([&] { return !d.busy (); });
  check (editor.selected () == count + 4 && read ().blueness == 40);
  constexpr std::array<float, 4> ordered{ 30, 0, 30, 40 };
  for (auto [i, value] : ordered | std::views::enumerate)
    check (present (find_instance (*editor.revisions ()[count + 1 + i], id))
               .params.as<lowlight_settings> ()
               .blueness
           == value);

  const auto manual = [&] (float value)
    {
      check (
          photo->actions.send (
              editor.id (),
              replace_settings{ id, lowlight_settings{ .blueness = value } })
          == action_result::changed);
    };
  _held (d, button (), "click 4 click 5",
         [&]
           {
             manual (7);
             check (!panels.loading_recipe ());
           });
  wait ([&] { return !d.busy (); });
  check (read ().blueness == 7);
  gtk::owned<GtkPopover> interrupted;
  _held (
      d, button (), "click 5",
      [&]
        {
          interrupted = gtk::hold (panels.menu (id));
          check (interrupted && panels.loading_recipe ());
        },
      [&] { manual (8); });
  check (!_marked (interrupted.get (), "Blue"));
  wait ([&] { return !d.busy (); });
  check (read ().blueness == 8);
  gtk_popover_popdown (interrupted.get ());
  check (!panels.loading_recipe ());

  // a duplicated value should still take the wheel to a different row
  d.settings ().set (hide_builtins, true);
  for (const auto &name : preset_names (d.store (), "lowlight"))
    check (remove_style (d.store (), name, "lowlight"));
  add ("A", 10);
  add ("B", 20);
  add ("C", 20);
  check (panels.focus (id));
  const auto index = editor.selected ();
  wheel ("click 4 click 4 click 4");
  check (read ().blueness == 10 && editor.selected () == index + 2
         && editor.control (id)->name == "proof");
  wheel ("click 5");
  check (read ().blueness == 20);
  auto *alias = panels.menu (id);
  check (_marked (alias, "B") && !_marked (alias, "C"));
  check (activate_preset (alias, "edit this preset..."));
  wait ([] { return window ("edit preset"); });
  auto *dialog = GTK_WIDGET (window ("edit preset"));
  auto *name = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (name
         && !g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (name)), "B"));
  click (dialog, "cancel");
  wait ([] { return !window ("edit preset"); });
  manual (8);
  manual (20);
  auto *fallback = panels.menu (id);
  check (_marked (fallback, "C"));
  gtk_popover_popdown (fallback);
  wheel ("click 4");
  save_preset (d.store (), "B",
               { lowlight_settings{ .blueness = 77 }, { "blueness" } }, {}, {},
               "B");
  wheel ("click 4");
  check (read ().blueness == 77);

  const instance_id producer{ 41 };
  const mask_id shape{ 9 };
  const preset_blend blend{
    producer,
    shape,
    { { shape, { producer, threshold{ guide::input, channel::red, .5f } } } }
  };
  save_preset (
      d.store (), "A",
      { lowlight_settings{ .blueness = 18 }, { "blueness" }, true, blend }, {},
      {}, "A");
  wheel ("click 4");
  const auto coverage = editor.control (id)->coverage;
  check (coverage && read ().blueness == 18);
  auto *copy = panels.menu (id);
  check (_marked (copy, "A") && activate_preset (copy, "delete this preset"));
  wait ([] { return window ("delete preset?"); });
  dialog = GTK_WIDGET (window ("delete preset?"));
  check (find (dialog,
               [] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)),
                                         "A");
                 }));
  click (dialog, "no");
  wait ([] { return !window ("delete preset?"); });
  wheel ("click 5");
  check (editor.control (id)->coverage == coverage && read ().blueness == 77);

  const auto revisions = editor.selected ();
  _held (
      d, button (), "click 5 click 5",
      [&] { check (!panels.reset (id) && !panels.loading_recipe ()); },
      [&] { check (panels.reset (id)); });
  wait ([&] { return !d.busy (); });
  check (editor.selected () == revisions + 1);
  _held (d, button (), "click 5 click 5", {}, [&] { manual (7); });
  wait ([&] { return !d.busy (); });
  check (editor.selected () == revisions + 4 && read ().blueness == 77);
}

static void
_documents (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  for (const auto *panel : { &input_colors, &output_colors })
    {
      check (panels.focus (*panel));
      const auto wheel = [&] (const char *command)
        { _pointer (d, _profile_button (d, *panel), command); };
      const auto before = editor.current ();
      wheel ("click 5");
      check (editor.current () == before
             && shortcut_feedback (d, "no presets"));
      const bool input = panel == &input_colors;
      const color_change first
          = input ? color_change{ .working = DT_COLORSPACE_PROPHOTO_RGB }
                  : color_change{ .output = output_color{
                                      { DT_COLORSPACE_DISPLAY_P3, "",
                                        DT_INTENT_PERCEPTUAL, 0, 203 } } };
      const color_change second
          = input ? color_change{ .working = DT_COLORSPACE_LIN_REC709 }
                  : color_change{ .output = output_color{
                                      { DT_COLORSPACE_ADOBERGB, "",
                                        DT_INTENT_PERCEPTUAL, 0, 203 } } };
      save_color_preset (d.store (), panel->name, "one", { first });
      save_color_preset (d.store (), panel->name, "one copy", { first });
      save_color_preset (d.store (), panel->name, "two", { second });
      _held (
          d, _profile_button (d, *panel), "click 5", [&]
            { check (!panels.reset (*panel) && !panels.loading_recipe ()); });
      wait ([&] { return !d.busy (); });
      check (editor.current () == before);
      wheel ("click 5");
      check (*editor.current () == with_colors (*before, first));
      auto *choice = panels.menu (*panel);
      check (_marked (choice, "one") && !_marked (choice, "one copy"));
      gtk_popover_popdown (choice);
      const auto original = editor.current ();
      wheel ("click 5");
      check (editor.current () == original);
      wheel ("click 5");
      check (*editor.current () == with_colors (*before, second));
      check (d.run ("undo")
             && *editor.current () == with_colors (*before, first));
      check (panels.focus (*panel));
      _held (
          d, _profile_button (d, *panel), "click 5",
          [&] { check (!panels.reset (*panel) && !panels.loading_recipe ()); },
          [&] { check (panels.reset (*panel)); });
      wait ([&] { return !d.busy (); });
      check (*editor.current () == *before);
      wheel ("click 4");
      check (*editor.current () == with_colors (*before, second));
    }

  const auto p3 = builtin_icc (DT_COLORSPACE_DISPLAY_P3);
  save_color_preset (
      d.store (), input_colors.name, "z",
      { { .input = input_color{ DT_COLORSPACE_FILE, p3.id () } },
        { { p3.id (), p3 } } });
  check (panels.focus (input_colors));
  _held (d, _profile_button (d, input_colors), "click 5");
  wait ([&] { return !d.busy (); });
  check (editor.current ()->color.icc == p3.id ());
  check (room.current ()->document.resources.assets.at (p3.id ()) == p3);
}

static void
_layer_menu (desktop &d, source_id source, revision_id ref,
             work_queue *workers)
{
  auto image = std::make_shared<bound_image> (
      d.store (), d.editor ()->current ()->document.version ().id,
      d.events ());
  auto &editor = image->document.editor;
  const auto id = editor.next_instance ().value ();
  check (image->actions.send (
             editor.id (), add_instance{ { id, defaults ("overlay"), false } })
         == action_result::changed);
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  {
    const auto original = d.editor ()->displayed_original ();
    check (original && original->source == editor.current ()->source);
    panel_stack panels (host, d.store (), image, d.events (), {}, 0,
                        editor_panels (), {}, {}, {}, original, {}, {},
                        workers);
    gtk_window_present (window);
    check (panels.focus (id));
    const auto before = editor.current ();
    check (!image->document.resources.originals.contains (source));
    auto *popup = panels.menu (id);
    check (popup && panels.loading_recipe () == bool (workers));
    check (activate_preset (popup, "layer"));
    const auto &resources = image->document.resources;
    if (workers)
      {
        wait ([&] { return !panels.loading_recipe (); });
        check (resources.originals.at (source).has_value ());
        check (
            editor.control (id)->params.as<overlay_settings> ().layer.revision
            == ref);
      }
    else
      {
        check (editor.current () == before && !panels.loading_recipe ());
        check (!resources.originals.contains (source)
               && !resources.revisions.contains (ref));
      }
  }
  gtk_window_destroy (window);
}

static void
_layer (desktop &d, version_id original, const std::filesystem::path &file)
{
  const auto source = read_document (d.store (), original);
  const auto ref = source.version.head.value ();
  auto available = source.resources;
  available.revisions.emplace (ref, source.root);
  save_preset (d.store (), "layer",
               { overlay_settings{ { ref, {} } }, { "layer", "source" } },
               available);
  _layer_menu (d, source.version.source, ref, nullptr);
  _layer_menu (d, source.version.source, ref, &d.workers ());
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &doc = room.current ()->document;
  const auto before = doc.editor.current ();
  check (panels.toggle ("overlay", {}));
  const auto id = panels.focused ().value ();
  const auto moved = file.parent_path () / "offline.tif";
  std::filesystem::rename (file, moved);
  _held (d, _module_button (d, id), "click 5 click 5");
  wait ([&] { return !d.busy () && posted (d, "original is offline"); });
  check (doc.editor.current () == before
         && !shortcut_feedback (d, "preset 'layer'"));
  check (!doc.resources.originals.contains (source.version.source)
         && !doc.resources.revisions.contains (ref));
  std::filesystem::rename (moved, file);

  check (panels.focus (output_colors));
  _pointer (d, _profile_button (d, output_colors), "click 5");
  const auto color = doc.editor.current ();
  check (color->output.type == DT_COLORSPACE_DISPLAY_P3
         && color->stack == before->stack);
  check (panels.focus (id));
  _pointer (d, _module_button (d, id), "click 5");
  check (doc.resources.originals.at (source.version.source).has_value ());
  check (doc.editor.control (id)->params.as<overlay_settings> ().layer.revision
         == ref);
  check (d.run ("undo") && doc.editor.current () == color);
}

int
main ()
{
  profile paths;
  _steps ();
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.presetwheel", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto file = paths.output / "wheel.tif";
  write_chart (file);
  const auto other = paths.output / "next.tif";
  write_chart (other, 6);
  const auto ids = import_photos (
      d.store (), d.events (),
      std::array{ prepare_import (file), prepare_import (other) });
  const auto photo = ids.front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  check (d.open (photo));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  d.panels ().show ("scopes", false);
  _operation (d);
  _documents (d);
  const auto reset_output
      = [&] { check (d.editor ()->panels ()->reset (output_colors)); };
  const auto current
      = [&] { return d.editor ()->current ()->document.editor.current (); };
  auto last = current ();
  _held (
      d, _profile_button (d, input_colors), "click 4 click 4",
      [&]
        {
          last = current ();
          check (d.open (ids.back ()));
        },
      reset_output);
  wait (
      [&]
        {
          return !d.busy ()
                 && d.editor ()->current ()->document.version ().id
                        == ids.back ();
        });
  _layer (d, photo, file);
  auto second = current ();
  check (d.editor ()->panels ()->focus (output_colors));
  _held (
      d, _profile_button (d, output_colors), "click 5",
      [&]
        {
          second = current ();
          d.close ();
        },
      reset_output);
  wait ([&] { return !d.window (); });
  check (*document_session::open (d.store (), ids.back ()).editor.current ()
         == *second);
  check (*document_session::open (d.store (), photo).editor.current ()
         == *last);
}
